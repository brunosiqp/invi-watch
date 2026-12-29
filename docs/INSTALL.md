# Install (generic)

The Invi specifics live in the private repository. This is the part anyone can follow.

## Gateway

1. In a virtual environment of its own: `pip install ".[voice,mic,release]"`, then download a Piper voice
   (`.onnx` + `.json`). Do not reuse an environment that has `pip-system-certs`: it replaces Python's TLS and
   the TLS server stops answering.
2. Build your server from `watchgw.Gateway` (your `brain`) and `watchgw.server.WatchServer`.
3. Choose how the watch reaches it:
   - **From anywhere** (iPhone hotspot): `server.start_ws()` on localhost behind a Cloudflare Tunnel, see
     [CLOUDFLARE.md](CLOUDFLARE.md).
   - **Local network**: `server.start()` with an `ssl.SSLContext`. Make the certificate the watch will pin with
     the gateway's fixed IP: `python tools/make_dev_cert.py certs --host 192.168.0.10`, and open the port only
     for your private network.
4. Try it with your own voice before the watch: `python tools/talk.py --host IP --port 8443 --cafile certs/gateway.pem`.

## Watch

1. Build and flash once over USB: [BRING-UP.md](BRING-UP.md). Later versions arrive by themselves: [UPDATES.md](UPDATES.md).
2. Tell it the networks and the gateway, also over USB, with the desktop program (`python tools/watch_app.py`,
   which also updates and tests the watch, pairs an iPhone and can copy this computer's Wi-Fi; `--demo` shows it
   without one) or from the command line.
   Nothing secret is compiled into the firmware, which is
   published in public releases: these values are stored only in the watch and survive updates.

```
python tools/setup_watch.py wifi
python tools/setup_watch.py gateway --url wss://watch.example.com/watch --tokens tokens.json --person me
python tools/setup_watch.py gateway --url tls://192.168.0.10:8443 --cert certs/gateway.pem     # local network
```

With `--tokens` and `--person` the token is created here, sent straight to the watch and never shown; only its
hash is stored. A running gateway accepts it at once, and the person's previous token stops working.

## Using it

| Gesture | Does |
|---|---|
| One tap | clock; on the Invi screen, starts talking; while talking, sends |
| Two taps | Invi |
| Hold | screen off |
| Side button (BOOT) | talk now, from any screen |
| Power button, short press | screen on or off |
