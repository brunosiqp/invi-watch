#include "ble.h"

#include <Preferences.h>
#include <ancs.h>
#include <esp32-hal-bt.h>
#include <health.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

#include "health_sync.h"
#include "net.h"

using namespace watch;

extern "C" void ble_store_config_init(void);   // no public header declares it
bool btInUse() { return true; }                // or the Arduino core gives the Bluetooth memory away at start

static const char* const NAME = "Invi Watch";
constexpr uint32_t WINDOW_MS = 120000, PROVE_MS = 15000, TYPE_MS = 70000, LAYOUT_MS = 15000;
constexpr int MAX_FAILURES = 3;
constexpr uint16_t NONE = BLE_HS_CONN_HANDLE_NONE;

// Written by the Bluetooth task, read by the UI loop (and the pairing window the other way round).
static volatile bool started, synced, paired, pairing, trusted, listening, cleanUp;
static volatile uint32_t pairingUntil, passkey, linkedAt, trustedAt, searchAt;
static volatile uint16_t peer = NONE;
static volatile int failures;
static volatile bool searchWanted;
static bool nameFirst = true;
static volatile int lastError, dropped;   // for bleReport()
static uint8_t ownAddress;

// ---- What the watch announces. ANCS is "solicited": it tells the iPhone this accessory wants notifications.
#define ANCS_UUID 0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4, 0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79
#define SOLICIT_ANCS 17, 0x15, ANCS_UUID
#define IS_WATCH 3, 0x19, 0xC0, 0x00
#define HAS_HID 3, 0x03, 0x12, 0x18    // some iOS versions only list accessories that announce a service they know
#define FULL_NAME 11, 0x09, 'I', 'n', 'v', 'i', ' ', 'W', 'a', 't', 'c', 'h'
// They do not fit in one packet (31 bytes). The second one is only sent when asked for and is lost more often,
// so pairing alternates which half goes first.
static const uint8_t PAIR_NAME[] = {2, 0x01, 0x06, FULL_NAME, IS_WATCH, HAS_HID}, PAIR_NAME_MORE[] = {SOLICIT_ANCS};
static const uint8_t PAIR_ANCS[] = {2, 0x01, 0x06, SOLICIT_ANCS, IS_WATCH}, PAIR_ANCS_MORE[] = {FULL_NAME};
static const uint8_t ADV_PRIVATE[] = {2, 0x01, 0x04, SOLICIT_ANCS};  // no name, not discoverable
static_assert(sizeof PAIR_NAME <= 31 && sizeof PAIR_ANCS <= 31, "an announcement has 31 bytes");

static int onGap(ble_gap_event* e, void*);

static void announce() {
  if (!synced || peer != NONE) return;
  ble_gap_adv_stop();
  if (!pairing && !paired) return;
  if (pairing) {
    if (nameFirst) ble_gap_adv_set_data(PAIR_NAME, sizeof PAIR_NAME);
    else ble_gap_adv_set_data(PAIR_ANCS, sizeof PAIR_ANCS);
    if (nameFirst) ble_gap_adv_rsp_set_data(PAIR_NAME_MORE, sizeof PAIR_NAME_MORE);
    else ble_gap_adv_rsp_set_data(PAIR_ANCS_MORE, sizeof PAIR_ANCS_MORE);
  } else {
    ble_gap_adv_set_data(ADV_PRIVATE, sizeof ADV_PRIVATE);
    ble_gap_adv_rsp_set_data(nullptr, 0);
  }
  ble_gap_adv_params p = {};
  p.conn_mode = BLE_GAP_CONN_MODE_UND;
  p.disc_mode = pairing ? BLE_GAP_DISC_MODE_GEN : BLE_GAP_DISC_MODE_NON;
  p.itvl_min = p.itvl_max = pairing ? BLE_GAP_ADV_ITVL_MS(100) : BLE_GAP_ADV_ITVL_MS(1022);  // slow saves battery
  int error = ble_gap_adv_start(ownAddress, nullptr, BLE_HS_FOREVER, &p, onGap, nullptr);
  if (error) lastError = error;
}

static void remember(bool on) {
  paired = on;
  Preferences p;
  if (!p.begin("invi-bt", false)) return;
  p.putBool("paired", on);
  p.end();
}

// ---- The iPhone's notifications. Everything below runs in the Bluetooth task.
static const ble_uuid128_t SERVICE = BLE_UUID128_INIT(ANCS_UUID);
static const ble_uuid128_t SOURCE = BLE_UUID128_INIT(0xBD, 0x1D, 0xA2, 0x99, 0xE6, 0x25, 0x58, 0x8C, 0xD9, 0x42, 0x01, 0x63, 0x0D, 0x12, 0xBF, 0x9F);
static const ble_uuid128_t CONTROL = BLE_UUID128_INIT(0xD9, 0xD9, 0xAA, 0xFD, 0xBD, 0x9B, 0x21, 0x98, 0xA8, 0x49, 0xE1, 0x45, 0xF3, 0xD8, 0xD1, 0x69);
static const ble_uuid128_t DATA = BLE_UUID128_INIT(0xFB, 0x7B, 0x7C, 0xCE, 0x6A, 0xB3, 0x44, 0xBE, 0xB5, 0x4B, 0xD6, 0x24, 0xE9, 0xC6, 0xEA, 0x22);

static uint16_t first, last, source, control, data, sourceSwitch, dataSwitch;
static AncsReply reply;
static struct { uint32_t uid; bool call, quiet; } waiting[8];
static uint8_t waitingCount;
static bool asking;
static uint32_t askedAt;

static void searchLater() { searchAt = millis() + 30000; searchWanted = true; }  // iOS may publish it later

static void askNext() {
  if (asking && millis() - askedAt < 5000) return;
  asking = false;
  if (!waitingCount || peer == NONE) return;
  uint8_t request[ANCS_REQUEST];
  ancsRequest(waiting[0].uid, request);
  reply.begin(waiting[0].uid);
  if (ble_gattc_write_flat(peer, control, request, sizeof request, nullptr, nullptr)) return;
  asking = true;
  askedAt = millis();
}

static void next() {
  asking = false;
  if (waitingCount) memmove(waiting, waiting + 1, --waitingCount * sizeof waiting[0]);
  askNext();
}

static void onNotify(uint16_t handle, os_mbuf* om) {
  uint8_t d[256];
  uint16_t n = 0;
  if (!listening || ble_hs_mbuf_to_flat(om, d, sizeof d, &n)) return;
  if (handle == source) {
    AncsEvent e;
    if (!parseAncsEvent(d, n, e) || !(e.worthIt || e.quiet) || waitingCount == sizeof waiting / sizeof waiting[0]) return;
    waiting[waitingCount++] = {e.uid, e.call, e.quiet};
    askNext();
  } else if (handle == data && asking) {
    AncsReply::Result r = reply.feed(d, n);
    if (r == AncsReply::More) return;
    char title[ANCS_TITLE + 1], text[256];
    PhoneHealth numbers;
    if (r == AncsReply::Done) {
      reply.parts(title, sizeof title, text, sizeof text);
      if (parsePhoneHealth(title, text, numbers)) { healthFromPhone(numbers); next(); return; }   // for the watch, not for the eyes
    }
    size_t len = r == AncsReply::Done && !waiting[0].quiet ? reply.text(text, sizeof text) : 0;
    if (len) netShowNotice(waiting[0].call ? 2 : 1, text, len);
    next();
  }
}

static int onSourceOn(uint16_t, const ble_gatt_error* e, ble_gatt_attr*, void*) {
  if (e->status) searchLater();
  else listening = true;
  return 0;
}

static int onDataOn(uint16_t conn, const ble_gatt_error* e, ble_gatt_attr*, void*) {
  static const uint8_t ON[2] = {1, 0};
  if (e->status || ble_gattc_write_flat(conn, sourceSwitch, ON, sizeof ON, onSourceOn, nullptr)) searchLater();
  return 0;
}

static int onDescriptor(uint16_t conn, const ble_gatt_error* e, uint16_t, const ble_gatt_dsc* d, void*) {
  if (!e->status) {
    if (ble_uuid_u16(&d->uuid.u) != BLE_GATT_DSC_CLT_CFG_UUID16) return 0;
    // The switch belongs to the closest characteristic before it.
    uint16_t owner = 0;
    for (uint16_t h : {source, control, data}) if (h < d->handle && h > owner) owner = h;
    if (owner == source) sourceSwitch = d->handle;
    if (owner == data) dataSwitch = d->handle;
    return 0;
  }
  static const uint8_t ON[2] = {1, 0};
  if (e->status != BLE_HS_EDONE || !sourceSwitch || !dataSwitch ||
      ble_gattc_write_flat(conn, dataSwitch, ON, sizeof ON, onDataOn, nullptr)) searchLater();
  return 0;
}

static int onCharacteristic(uint16_t conn, const ble_gatt_error* e, const ble_gatt_chr* c, void*) {
  if (!e->status) {
    if (!ble_uuid_cmp(&c->uuid.u, &SOURCE.u)) source = c->val_handle;
    if (!ble_uuid_cmp(&c->uuid.u, &CONTROL.u)) control = c->val_handle;
    if (!ble_uuid_cmp(&c->uuid.u, &DATA.u)) data = c->val_handle;
    return 0;
  }
  if (e->status != BLE_HS_EDONE || !source || !control || !data ||
      ble_gattc_disc_all_dscs(conn, first, last, onDescriptor, nullptr)) searchLater();
  return 0;
}

static int onService(uint16_t conn, const ble_gatt_error* e, const ble_gatt_svc* s, void*) {
  if (!e->status) { first = s->start_handle; last = s->end_handle; return 0; }
  if (e->status != BLE_HS_EDONE || !first || ble_gattc_disc_all_chrs(conn, first, last, onCharacteristic, nullptr)) searchLater();
  return 0;
}

static void searchNotifications(uint16_t conn) {
  first = last = source = control = data = sourceSwitch = dataSwitch = 0;
  if (ble_gattc_disc_svc_by_uuid(conn, &SERVICE.u, onService, nullptr)) searchLater();
}

static int onMtu(uint16_t conn, const ble_gatt_error*, uint16_t, void*) {  // one question at a time
  searchNotifications(conn);
  return 0;
}

// ---- Who is on the other side.
static void closePairing() {
  pairing = false;
  passkey = 0;
}

static bool counted;      // one failure per connection, however many events it causes

static void refuse(uint16_t conn, bool failed = true) {
  passkey = 0;
  if (pairing && failed && !counted) {
    counted = true;
    if (++failures >= MAX_FAILURES) closePairing();   // nobody gets to guess for long
  }
  ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

static int onGap(ble_gap_event* e, void*) {
  ble_gap_conn_desc d;
  switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
      if (e->connect.status) { announce(); break; }
      linkedAt = millis();
      peer = e->connect.conn_handle;
      counted = false;
      ble_gap_security_initiate(peer);
      break;
    case BLE_GAP_EVENT_DISCONNECT:
      peer = NONE;
      trusted = listening = searchWanted = asking = false;
      waitingCount = 0;
      passkey = 0;
      announce();
      break;
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
      if (!pairing || e->passkey.params.action != BLE_SM_IOACT_DISP) { refuse(e->passkey.conn_handle); break; }
      ble_sm_io io = {};
      io.action = BLE_SM_IOACT_DISP;
      io.passkey = 100000 + esp_random() % 900000;
      if (ble_sm_inject_io(e->passkey.conn_handle, &io)) refuse(e->passkey.conn_handle);
      else passkey = io.passkey;
      break;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING:   // the iPhone forgot us: only a new pairing window may replace the bond
      if (!pairing || ble_gap_conn_find(e->repeat_pairing.conn_handle, &d)) return BLE_GAP_REPEAT_PAIRING_IGNORE;
      ble_store_util_delete_peer(&d.peer_id_addr);
      return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_ENC_CHANGE:
      // The iPhone may encrypt by itself and never answer our own request, which then expires 30 s later. The link is
      // already proven: dropping it would only bring the same notifications again.
      if (e->enc_change.status && trusted && !ble_gap_conn_find(e->enc_change.conn_handle, &d) &&
          d.sec_state.encrypted && d.sec_state.authenticated) break;
      if (e->enc_change.status || ble_gap_conn_find(e->enc_change.conn_handle, &d)) {
        lastError = e->enc_change.status;
        refuse(e->enc_change.conn_handle, passkey || lastError != BLE_HS_ENOTCONN);  // gave up before the code: no guess
        break;
      }
      if (!d.sec_state.encrypted || !d.sec_state.authenticated) {  // connected without typing the code
        ble_store_util_delete_peer(&d.peer_id_addr);
        refuse(e->enc_change.conn_handle);
        break;
      }
      if (pairing) { closePairing(); remember(true); cleanUp = true; }
      trusted = true;
      trustedAt = millis();
      if (ble_gattc_exchange_mtu(e->enc_change.conn_handle, onMtu, nullptr)) searchNotifications(e->enc_change.conn_handle);
      break;
    case BLE_GAP_EVENT_NOTIFY_RX:
      if (trusted) onNotify(e->notify_rx.attr_handle, e->notify_rx.om);
      break;
    default: break;
  }
  return 0;
}

static void onSync() {
  ble_hs_util_ensure_addr(0);
  ble_hs_id_infer_auto(0, &ownAddress);
  synced = true;
  announce();
}

static bool start() {
  if (started) return true;
  if (nimble_port_init() != ESP_OK) return false;
  ble_hs_cfg.sync_cb = onSync;
  ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
  ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
  ble_hs_cfg.sm_bonding = 1;
  ble_hs_cfg.sm_mitm = 1;                      // demands the code
  ble_hs_cfg.sm_sc = 1;
  ble_hs_cfg.sm_our_key_dist = ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_svc_gap_init();
  ble_svc_gatt_init();
  ble_svc_gap_device_name_set(NAME);
  ble_svc_gap_device_appearance_set(0x00C0);   // a watch
  ble_store_config_init();
  nimble_port_freertos_init([](void*) {
    nimble_port_run();
    nimble_port_freertos_deinit();
  });
  started = true;
  return true;
}

void bleBegin() {
  Preferences p;
  if (p.begin("invi-bt", true)) {
    paired = p.getBool("paired", false);
    p.end();
  }
  if (paired) start();
}

void bleLoop(uint32_t now) {
  static uint32_t layoutAt;
  if (!started) return;
  if (pairing) {
    if ((int32_t)(now - pairingUntil) >= 0 && passkey == 0) { closePairing(); announce(); }
    else if (peer == NONE && now - layoutAt >= LAYOUT_MS) { layoutAt = now; nameFirst = !nameFirst; announce(); }
  }
  uint16_t conn = peer;
  if (conn == NONE) return;
  if (!trusted && now - linkedAt > (passkey ? TYPE_MS : PROVE_MS)) {   // nobody holds the place by staying quiet
    ++dropped;
    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    linkedAt = now;
  }
  if (trusted && searchWanted && (int32_t)(now - searchAt) >= 0) { searchWanted = false; searchNotifications(conn); }
  if (trusted && cleanUp && now - trustedAt > 3000) {   // one iPhone only: the new one replaces the others
    cleanUp = false;
    ble_gap_conn_desc d;
    ble_addr_t peers[4];
    int n = 0;
    if (!ble_gap_conn_find(conn, &d) && !ble_store_util_bonded_peers(peers, &n, 4))
      for (int i = 0; i < n; ++i) if (ble_addr_cmp(&peers[i], &d.peer_id_addr)) ble_store_util_delete_peer(&peers[i]);
  }
}

void bleSnapshot(Snapshot& out) {
  out.pairing = pairing;
  out.passkey = passkey;
}

bool blePair() {
  if (!start()) return false;
  failures = 0;
  passkey = 0;
  pairingUntil = millis() + WINDOW_MS;
  pairing = true;
  if (peer != NONE) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);  // then it announces again
  else announce();
  return true;
}

bool bleForget() {
  closePairing();
  remember(false);
  if (!start()) return false;
  for (uint32_t since = millis(); !synced && millis() - since < 3000;) delay(10);
  if (peer != NONE) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
  else ble_gap_adv_stop();
  return ble_store_clear() == 0;
}

const char* bleStatus() { return pairing ? "pareando" : trusted ? "conectado" : paired ? "aguardando" : "desligado"; }
bool bleNotifications() { return listening; }

void bleReport(Print& out) {
  out.printf("ligado=%s\nanunciando=%s\nligacao=%s\ncodigo_na_tela=%s\nfalhas=%d\nderrubados=%d\nultimo_erro=%d\n",
             synced ? "sim" : "nao", synced && ble_gap_adv_active() ? "sim" : "nao", peer != NONE ? "sim" : "nao",
             passkey ? "sim" : "nao", (int)failures, (int)dropped, (int)lastError);
}
