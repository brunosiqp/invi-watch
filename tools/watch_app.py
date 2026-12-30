"""Programa do relógio para o computador: ver, configurar, testar e atualizar pelo cabo USB.

  python tools/watch_app.py            procura o relógio no USB sozinho
  python tools/watch_app.py --demo     com um relógio de mentira, para conhecer o programa
  python tools/watch_app.py --tokens ARQUIVO --person ana        já preenche a aba Conexão

Usa os mesmos comandos de setup_watch.py e grava firmware com watch_flash.py. Senhas e tokens vão direto
para o relógio: o programa não guarda nem mostra nenhum deles.

Precisa de pyserial, esptool, cryptography, pillow e miniaudio (pip install pyserial esptool cryptography pillow miniaudio).
"""

import argparse
import base64
import math
import os
import queue
import struct
import sys
import tempfile
import threading
import time
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT), str(ROOT / "tools")]

import pc_wifi  # noqa: E402
import setup_watch as sw  # noqa: E402
import watch_diary as diary  # noqa: E402
import watch_flash as wf  # noqa: E402
from watchgw.updates import parse_version  # noqa: E402

BACKUP = ROOT / "fabrica-t-watch-ultra.bin"
DIARY = ROOT / "logs" / "diario-do-relogio.csv"
BG, PANEL, LINE, INK, MUTED, GREEN, GOLD, RED = ("#04070b", "#0b1118", "#1b2733", "#e6f1f7", "#8aa0b0",
                                                 "#16c60c", "#ffc45a", "#ff6b6b")
BLUE = "#3987e5"
POLL_MS = 4000


class DemoWatch:
    """Responde como firmware/src/settings.cpp, sem aparelho."""

    def __init__(self):
        self.values = {"ssid1": "iPhone", "ssid2": "", "ssid3": "", "host": "relogio.example.com", "port": "443",
                       "path": "/watch", "token": "x", "volume": "80", "mic": "18", "altura": "170", "peso": "70",
                       "meta": "8000", "levantar": "1"}
        self.out, self.version, self.bluetooth, self.presses = [], "0.1.0", "desligado", 0

    def write(self, data):
        cmd, _, rest = data.decode("ascii").strip().partition(" ")
        v = self.values
        if cmd == "info":
            self.out += [f"versao={self.version}", "particao=app0", "wifi=sim 172.20.10.2 -52 dBm", "conectado=sim",
                         "versao_nova=nenhuma", "dispositivo=pulso-01", f"gateway={v['host']}:{v['port']}{v['path']}",
                         f"token={'sim' if v['token'] else 'nao'}", "certificado=publico", f"volume={v['volume']}",
                         f"microfone={v['mic']}", *(f"rede{i}={v[f'ssid{i}'].encode().hex()}" for i in (1, 2, 3)),
                         "bateria=82", "carregando=sim", "cabo=sim", "anotacoes=170", f"hora={int(time.time())}", "memoria_livre=182000",
                         "sensor_movimento=sim", "passos=6482", "metros=4563", "kcal=233", f"altura={v['altura']}",
                         f"peso={v['peso']}", f"meta={v['meta']}", f"levantar={'sim' if v['levantar'] == '1' else 'nao'}",
                         "semana=3120,9204,7015,1200,8450,5333,6482", "movimento=andando", "imagem=nao", "imagem_fraca=nao", "som=nao", "memoria_minima=91000", f"bluetooth={self.bluetooth}", "avisos_iphone=nao",
                         *(f"{name}={self.presses}" for name in ("toques", "botao_lateral", "botao_liga"))]
            self.presses += 1
        elif cmd == "redes":
            self.out += [f"rede {p} {n.encode().hex()}" for n, p in (("iPhone", -48), ("Escritório", -61), ("Vizinho", -80))]
        elif cmd == "gravar":
            key, _, value = rest.partition(" ")
            v[key] = bytes.fromhex(value).decode()
        elif cmd == "microfone":
            pcm = b"".join(struct.pack("<h", int(9000 * math.sin(i / 6))) for i in range(48000))
            self.out += ["pcm " + base64.b64encode(pcm[i:i + 48]).decode() for i in range(0, len(pcm), 48)]
            self.out.append(f"gravado {len(pcm)}")
        elif cmd == "bluetooth":
            self.bluetooth = "pareando" if rest == "parear" else "desligado"
        elif cmd == "internet":
            self.out.append("internet=ok 640 ms")
        elif cmd == "diario":
            first = int(time.time()) // 300 * 300 - 170 * 300
            for i in range(int(rest) + 1, 171):
                asleep = 20 < i < 110
                self.out.append(f"diario={i},{first + i * 300},{4150 - i * 5},{100 - i * 100 // 176},{0 if i < 170 else 1},300,"
                                f"{0 if asleep else 20 + i * 37 % 90},{0 if asleep else i % 4},{i % 2},{i % 3},{i * 30},280,0")
        elif cmd not in ("assinatura", "tom", "atualizar", "hora", "aviso", "reiniciar", "apagar", "vibrar", "cores"):
            self.out.append("erro: comando ou valor invalido")
            return
        self.out.append("ok")

    def readline(self):
        return (self.out.pop(0) + "\n").encode() if self.out else b""

    def close(self):
        pass


class Link:
    """A conexão com o relógio. Só a linha de trabalho do programa mexe nela, uma operação por vez."""

    def __init__(self, port=None, demo=False):
        self.fixed, self.demo = port, DemoWatch() if demo else None
        self.name = self.port = self.console = None

    def find(self):
        if self.demo:
            return "demonstração"
        if self.fixed:
            return self.fixed
        from serial.tools import list_ports
        found = [p.device for p in list_ports.comports() if p.vid == 0x303A]
        if len(found) > 1:
            raise sw.WatchError(f"há mais de um aparelho no USB ({', '.join(found)}). Deixe só o relógio.")
        return found[0] if found else None

    def open(self):
        """O nome da porta, ou None se não há relógio no cabo."""
        name = self.find()
        if name != self.name or not name:
            self.close()
        if name and not self.console:
            self.port = self.demo or sw.open_port(name)
            self.name, self.console = name, sw.Console(self.port)
        return name

    def close(self):
        if self.port:
            try:
                self.port.close()
            except OSError:
                pass
        self.name = self.port = self.console = None

    def state(self):
        """None sem cabo; {} com um aparelho que não responde (firmware de fábrica); senão as informações."""
        try:
            if not self.open():
                return None
        except OSError as exc:
            self.close()
            raise sw.WatchError("não consegui abrir a porta do relógio. Outro programa está usando?") from exc
        try:
            return info(self.console)
        except sw.WatchError:
            return {}
        except OSError:            # o cabo saiu no meio
            self.close()
            return None

    def is_factory(self, tries=4):
        """Só é "de fábrica" quem fica calado várias vezes seguidas: um relógio nosso pode estar só ligando."""
        for _ in range(tries):
            state = self.state()
            if state is None:
                raise sw.WatchError("conecte o relógio no USB")
            if state:
                return False
        return True

    def wait_back(self, seconds=40):
        """Depois de gravar ou reiniciar, a porta some e volta."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            time.sleep(1)
            try:
                state = self.state()
            except sw.WatchError:  # a porta ainda está voltando
                continue
            if state:
                return state
        raise sw.WatchError("o relógio não voltou a responder. Aperte RST uma vez e veja se a tela acende.")


def info(console):
    return dict(line.split("=", 1) for line in console.command("info", timeout=3) if "=" in line)


def saved_networks(state):
    names = []
    for i in range(1, sw.SLOTS + 1):
        try:
            names.append(bytes.fromhex(state.get(f"rede{i}", "")).decode("utf-8", "replace"))
        except ValueError:
            names.append("")
    return names


def gateway_url(state):
    address = state.get("gateway", "")
    if not address or address.startswith(":"):
        return ""
    return ("wss://" if "/" in address else "tls://") + address


def slot_for(names, name, chosen):
    """Onde gravar a rede: no lugar dela, se já existe; senão no primeiro livre; senão no escolhido."""
    for wanted in (name, ""):
        if wanted in names:
            return names.index(wanted) + 1
    return chosen


def internet_verdict(answer):
    """(passou, explicação) do que o relógio respondeu sobre a internet."""
    if answer.startswith("ok"):
        return True, "chega ao GitHub em " + answer[3:]
    if answer.startswith("certificado"):
        return False, "esta rede inspeciona o tráfego (comum em empresas), e o relógio recusa por segurança"
    return False, {"sem wifi": "o relógio não está em nenhuma rede", "sem dns": "a rede não tem internet",
                   }.get(answer, f"o GitHub não respondeu ({answer})")


def check_all(console):
    """Os testes que não precisam de ninguém olhando: [(nome, passou, detalhe)]."""
    results = []

    def step(name, job):
        try:
            results.append((name, *job()))
        except sw.WatchError as exc:
            results.append((name, False, str(exc)))
    state = info(console)
    battery, drift = int(state.get("bateria", -1)), abs(int(state.get("hora", 0)) - int(time.time()))
    step("Bateria", lambda: (battery >= 0, f"{battery}%" if battery >= 0 else "sem leitura"))
    step("Relógio", lambda: (drift <= 5, "hora certa" if drift <= 5 else f"{drift} s de diferença"))
    step("Movimento", lambda: (state.get("sensor_movimento") == "sim", "contador de passos ligado"
                               if state.get("sensor_movimento") == "sim" else "o sensor não respondeu"))
    step("Assinatura", lambda: (console.command("assinatura", timeout=20) is not None, "recusa atualização falsa"))

    def networks():
        found = console.networks()
        return bool(found), f"{len(found)} redes por perto"
    step("Wi-Fi", networks)

    def internet():
        end = time.monotonic() + 25      # a busca de redes acima derruba a conexão por alguns segundos
        while any(saved_networks(state)) and not info(console).get("wifi", "").startswith("sim") and time.monotonic() < end:
            time.sleep(1)
        lines = console.command("internet", timeout=55)
        return internet_verdict(next((x[9:] for x in lines if x.startswith("internet=")), ""))
    step("Internet", internet)
    lowest = int(info(console).get("memoria_minima", 0))   # depois da internet, que é o que mais gasta
    step("Memória", lambda: (lowest > 20000, f"mínimo livre de {lowest // 1024} KB"))
    return results


def health_text(state):
    """Os passos de hoje e da semana, em palavras."""
    if "passos" not in state:
        return "—"
    def number(n):
        return f"{int(n):,}".replace(",", ".")
    heard = int(state.get("saude_iphone", 0))
    workout = int(state.get("treino", -1))
    km = f"{int(state['metros']) / 1000:.2f}".replace(".", ",")
    lines = [f"Hoje: {number(state['passos'])} passos, cerca de {km} km e {state['kcal']} kcal"
             + (f", {workout} min de treino" if workout > 0 else "")]
    if heard:
        lines.append(f"Vindos do app Saúde às {time.strftime('%H:%M', time.localtime(heard))}. O relógio soma a partir daí.")
    days, today = ("seg", "ter", "qua", "qui", "sex", "sáb", "dom"), time.localtime().tm_wday
    week = state.get("semana", "").split(",")[:-1]
    lines.append("   ".join(f"{days[(today - len(week) + i) % 7]} {number(n)}" for i, n in enumerate(week)))
    if state.get("sensor_movimento") != "sim":
        lines.append("O sensor de movimento não respondeu.")
    return "\n".join(lines)


def is_newer(new, current):
    a, b = parse_version(new), parse_version(current)
    return bool(a and b and a > b)


def signal(wifi):
    """'sim 172.20.10.2 -52 dBm' -> '172.20.10.2, sinal bom'."""
    parts = wifi.split()
    if not parts:
        return "—"
    if parts[0] != "sim" or len(parts) < 3:
        return "sem conexão"
    power = int(parts[2])
    return f"{parts[1]}\nsinal " + ("ótimo" if power > -55 else "bom" if power > -70 else "fraco")


class Meter(tk.Frame):
    """Uma linha fina de andamento. `None` = não se sabe quanto falta."""

    def __init__(self, parent):
        super().__init__(parent, bg=LINE, height=4)
        self.fill, self.at, self.moving = tk.Frame(self, bg=GREEN), 0.0, False
        self.set(0)

    def set(self, fraction):
        if fraction is None:
            if not self.moving:
                self.moving = True
                self.step()
            return
        self.moving = False
        self.fill.place(relx=0, rely=0, relheight=1, relwidth=fraction)

    def step(self):
        if self.moving:
            self.at = (self.at + 0.02) % 1.25
            self.fill.place(relx=self.at - 0.25, rely=0, relheight=1, relwidth=0.25)
            self.after(30, self.step)


class DiaryChart(tk.Canvas):
    """A bateria no tempo e, embaixo, os minutos de tela acesa em cada hora. Passe o mouse para ver os números."""

    def __init__(self, parent, px):
        super().__init__(parent, bg=PANEL, highlightthickness=0, width=px(560), height=px(250))
        self.px, self.run, self.points, self.columns = px, [], [], []
        self.bind("<Configure>", lambda _: self.draw())
        self.bind("<Motion>", lambda event: self.point_at(event.x))
        self.bind("<Leave>", lambda _: self.delete("mouse"))

    def show(self, run):
        self.run = run
        self.draw()

    def text(self, x, y, text, anchor, color=MUTED, **more):
        return self.create_text(x, y, text=text, anchor=anchor, fill=color, font=("Segoe UI", 9), **more)

    def draw(self):
        self.delete("all")
        self.points, self.columns = [], []
        run, px = self.run, self.px
        if len(run) < 2 or run[-1].time <= run[0].time:
            return
        start, end = run[0].time, run[-1].time
        left, right, bottom = px(44), self.winfo_width() - px(44), self.winfo_height() - px(20)
        top, middle, base = px(24), round(bottom * 0.60), bottom        # a bateria em cima, a tela embaixo
        self.area = left, right, top, base
        self.at = lambda t: left + (right - left) * (t - start) / (end - start)
        step = next((h for h in (1, 2, 3, 6, 12, 24) if (end - start) / 3600 / h <= 8), 48) * 3600
        midnight = start - (time.localtime(start).tm_hour * 3600 + time.localtime(start).tm_min * 60 + time.localtime(start).tm_sec)

        self.text(0, 0, "Bateria", "nw", INK)
        height = lambda percent: middle - (middle - top) * percent / 100
        for percent in (0, 50, 100):
            self.create_line(left, height(percent), right, height(percent), fill=LINE)
            self.text(left - px(8), height(percent), f"{percent}%", "e")
        good = [e for e in run if e.percent >= 0]
        self.points = [(self.at(e.time), height(e.percent), e) for e in good]
        line = []
        for i, (x, y, e) in enumerate(self.points):
            if i and e.time - good[i - 1].time > diary.GAP:             # desligado: a linha não inventa o meio
                self.trace(line)
                line = []
            line += [x, y]
        self.trace(line)
        if self.points:
            x, y, e = self.points[-1]
            r = px(4)
            self.create_oval(x - r, y - r, x + r, y + r, fill=GREEN, outline=PANEL, width=px(2))
            self.text(x + px(8), y, f"{e.percent}%", "w", INK)

        self.text(0, middle + px(16), "Tela acesa, em minutos por hora", "nw", INK)
        hours = diary.lit_by_hour(run)
        most = max(5, *(m for _, m in hours))
        roof = middle + px(42)
        for value in (0, most):
            y = base - (base - roof) * value / most
            self.create_line(left, y, right, y, fill=LINE)
            self.text(left - px(8), y, f"{value:.0f}", "e")
        for hour, minutes in hours:
            a, b = max(self.at(hour), left), min(self.at(hour + 3600), right)
            half = min(px(24), b - a - px(2)) / 2
            if minutes and half > 0:
                self.create_rectangle((a + b) / 2 - half, base - max((base - roof) * minutes / most, 1), (a + b) / 2 + half, base, fill=BLUE, width=0)
            self.columns.append((a, b, hour, minutes))
        mark = midnight
        while mark <= end:
            if mark >= start:
                self.text(self.at(mark), base + px(4), time.strftime("%Hh", time.localtime(mark)), "n")
            mark += step

    def trace(self, line):
        if len(line) >= 4:
            self.create_line(*line, fill=GREEN, width=self.px(2), capstyle="round", joinstyle="round")

    def point_at(self, mouse):
        self.delete("mouse")
        if not self.points:
            return
        left, right, top, base = self.area
        x, y, e = min(self.points, key=lambda p: abs(p[0] - mouse))
        minutes = next((m for a, b, _, m in self.columns if a <= x <= b), 0)
        self.create_line(x, top, x, base, fill=MUTED, tags="mouse")
        text = (f"{time.strftime('%d/%m %H:%M', time.localtime(e.time))}   {e.percent}%   {e.millivolts / 1000:.2f} V\n".replace(".", ",")
                + f"nesta hora, {minutes:.0f} min de tela acesa")
        near_right = x > (left + right) / 2
        label = self.text(x + self.px(-10 if near_right else 10), top + self.px(4), text, "ne" if near_right else "nw", INK, tags="mouse")
        a, b, c, d = self.bbox(label)
        self.create_rectangle(a - self.px(6), b - self.px(4), c + self.px(6), d + self.px(4), fill=LINE, width=0, tags="mouse")
        self.tag_raise(label)


class App:
    def __init__(self, root, link, tokens="", person="", backup=BACKUP, notes=None):
        self.root, self.link, self.backup = root, link, Path(backup)
        self.diary, self.diary_seen = diary.Diary(notes), None
        self.jobs, self.results = queue.Queue(), queue.Queue()
        self.busy, self.state, self.release, self.networks = None, None, None, []
        self.clock_set = False
        self.build(tokens, person)
        threading.Thread(target=self.work, daemon=True).start()
        root.after(60, self.pump)
        self.poll()

    # ---- Trabalho fora da tela, para a janela nunca travar.
    def work(self):
        while True:
            job, done = self.jobs.get()
            try:
                value, error = job(), None
            except (sw.WatchError, wf.FlashError, pc_wifi.WifiError) as exc:
                value, error = None, str(exc)
            except SystemExit as exc:
                value, error = None, str(exc.code)
            except Exception as exc:  # noqa: BLE001  (a janela precisa contar o que houve, nunca sumir)
                value, error = None, f"{type(exc).__name__}: {exc}"
            self.results.put((done, value, error))

    def pump(self):
        while not self.results.empty():
            done, value, error = self.results.get()
            done(value, error)
        self.root.after(60, self.pump)

    def do(self, title, job, then=None):
        """Uma ação pedida pela pessoa: bloqueia os botões, mostra o andamento e o resultado."""
        if self.busy:
            return
        self.busy = title
        self.say(title + "...", MUTED)
        self.bar(None)
        self.refresh()

        def done(value, error):
            self.busy = None
            self.bar(0)
            if error:
                self.say(error[:1].upper() + error[1:], RED)
            else:
                self.say(then(value) if then else "Pronto.", GREEN)
            self.refresh()
            self.look()
        self.jobs.put((job, done))

    def poll(self):
        if not self.busy and self.jobs.empty():
            self.look()
        self.root.after(POLL_MS, self.poll)

    def look(self):
        def done(state, error):
            self.state = state if not error else None
            if error and not self.busy:
                self.say(error, RED)
            self.refresh()
            if self.state and not self.clock_set:   # o relógio pode ainda não ter rede para acertar a hora
                self.clock_set = True
                self.jobs.put((lambda: self.link.console.command(f"hora {int(time.time())}"), lambda *_: None))
            if state is None:
                self.clock_set = False
            newest = (self.state or {}).get("anotacoes")
            if newest and newest != self.diary_seen:
                self.diary_seen = newest
                self.jobs.put((lambda: self.read_diary(int(newest)), self.show_diary))
        self.jobs.put((self.link.state, done))

    def progress(self, fraction):
        self.results.put((lambda value, _: self.bar(value), fraction, None))

    # ---- Diário de bateria e uso.
    def read_diary(self, newest):
        return self.diary.add(self.link.console.command(f"diario {self.diary.after(newest)}", timeout=30))

    def show_diary(self, _=None, error=None):
        if error:
            self.diary_seen = None        # tenta de novo na próxima olhada
            return
        run = self.diary.off_cable()
        self.use.configure(text=diary.summary(run))
        self.chart.show(run)

    def open_diary(self):
        path = self.diary.path
        if not path or not path.exists():
            self.say("Ainda não há anotações guardadas neste computador.", GOLD)
        else:
            os.startfile(path)            # no programa de planilhas da pessoa

    # ---- Ações.
    def restart(self, value=None):
        self.link.console.command("reiniciar")
        self.link.close()
        self.link.wait_back()
        return value

    def set_volume(self):
        level = int(self.volume.get())
        self.do("Ajustando o volume", lambda: self.link.console.store("volume", level),
                lambda _: f"Volume em {level}. Vale a partir da próxima resposta.")

    def set_mic(self):
        gain = int(self.mic.get())
        self.do("Ajustando o microfone", lambda: self.restart(self.link.console.store("mic", gain)),
                lambda _: f"Microfone em {gain} dB.")

    def save_health(self):
        values = {key: field.get().strip() for key, field in self.body.items()}
        raise_on = self.raise_on.get()

        def job():
            limits = {"altura": (100, 230), "peso": (25, 300), "meta": (500, 60000)}
            for key, value in values.items():
                low, high = limits[key]
                if not value.isdigit() or not low <= int(value) <= high:
                    raise sw.WatchError(f"{key}: use um número inteiro de {low} a {high}")
            for key, value in values.items():
                self.link.console.store(key, value)
            self.link.console.store("levantar", int(raise_on))
        self.do("Gravando", job, lambda _: "Gravado. Fica só no relógio.")

    def put_picture(self, low=False):
        name = filedialog.askopenfilename(title="Imagem para pouca bateria" if low else "Imagem da tela parada", filetypes=[("Imagem", "*.png *.jpg *.jpeg *.webp *.bmp")])
        if not name:
            return

        def action(flasher):
            flasher.write([(wf.PICTURE_LOW if low else wf.PICTURE, wf.picture(name))])
            if self.link.wait_back().get("imagem_fraca" if low else "imagem") != "sim":
                raise sw.WatchError("o relógio voltou sem a imagem. Tente de novo.")
        self.flash("Gravando a imagem", action, "Imagem gravada. Ela aparece com 20% de bateria ou menos." if low
                   else "A imagem está na tela parada do relógio.")

    def remove_picture(self):
        def action(flasher):
            flasher.write([(wf.PICTURE, wf.blank(0x1000)), (wf.PICTURE_LOW, wf.blank(0x1000)), (wf.ANIMATION, wf.blank(0x1000)), (wf.ANIMATION_LOW, wf.blank(0x1000))])
            self.link.wait_back()
        self.flash("Tirando as imagens", action, "A tela da hora voltou ao normal.")

    def put_sound(self):
        name = filedialog.askopenfilename(title="Som da animação", filetypes=[("Som", "*.wav *.mp3 *.flac *.ogg")])
        if not name:
            return

        def action(flasher):
            flasher.write([(wf.SOUND, wf.sound(name))])
            if self.link.wait_back().get("som") != "sim":
                raise sw.WatchError("o relógio voltou sem o som. Tente de novo.")
        self.flash("Gravando o som", action, "Som gravado. Ele toca junto com a animação, a cada toque.")

    def remove_sound(self):
        def action(flasher):
            flasher.write([(wf.SOUND, wf.blank(0x1000))])
            self.link.wait_back()
        self.flash("Tirando o som", action, "A animação voltou a ser muda.")

    def show_red(self):
        def job():
            self.link.console.command("gesto bateria 15")
            if self.link.console.command("tela")[-1] == "tela=apagada":
                self.link.console.command("gesto liga")
        self.do("Fingindo pouca bateria", job, lambda _: "O relógio fica vermelho por 2 minutos. Toque nele e olhe.")

    def send_message(self):
        text = " ".join(self.message.get().split())
        if text:
            self.do("Enviando", lambda: self.link.console.command("aviso " + text[:80].encode().hex()),
                    lambda _: "Mensagem no relógio.")

    def scan(self):
        def done(found):
            self.networks = found
            self.network["values"] = [f"{name}  ({power} dBm)" for name, power in found]
            if not found:
                return "Nenhuma rede. No iPhone, ligue Maximizar Compatibilidade e deixe Acesso Pessoal aberto."
            self.network.current(0)
            return f"{len(found)} redes que o relógio enxerga."
        self.do("O relógio está procurando redes", lambda: self.link.console.networks(), done)

    def save_network(self):
        i, slot, password = self.network.current(), self.slot.current() + 1, self.password.get()
        if i < 0:
            self.say("Procure as redes e escolha uma.", GOLD)
            return
        name = self.networks[i][0]
        self.password.set("")

        def job():
            self.link.console.store(f"ssid{slot}", name)
            self.link.console.store(f"pass{slot}", password)
            self.restart()
        self.do(f"Gravando {name}", job, lambda _: f"{name} gravada. O relógio reiniciou e vai conectar.")

    def use_pc_network(self):
        slots, chosen = saved_networks(self.state or {}), self.slot.current() + 1

        def job():
            name, password = pc_wifi.current()
            if name not in dict(self.link.console.networks()):
                raise sw.WatchError(f"o relógio não enxerga a rede {name}. Ele só usa Wi-Fi de 2,4 GHz.")
            slot = slot_for(slots, name, chosen)
            self.link.console.store(f"ssid{slot}", name)
            self.link.console.store(f"pass{slot}", password)
            self.restart()
            for _ in range(25):
                state = self.link.state() or {}
                if state.get("wifi", "").startswith("sim"):
                    return name, state["wifi"].split()[1]
                time.sleep(1)
            raise sw.WatchError(f"gravei a rede {name}, mas o relógio ainda não entrou nela")
        self.do("Passando a rede deste computador para o relógio", job, lambda r: f"O relógio entrou em {r[0]}, com o endereço {r[1]}.")

    def pair_iphone(self):
        self.do("Abrindo o pareamento", lambda: self.link.console.command("bluetooth parear"),
                lambda _: "Aberto por 2 minutos. No iPhone: Ajustes > Bluetooth > Invi Watch, e digite o código que aparecer no relógio.")

    def forget_iphone(self):
        if messagebox.askyesno("Esquecer iPhone", "Apagar o iPhone do relógio e desligar o Bluetooth?\n\n"
                               "No iPhone, use também Esquecer Este Dispositivo."):
            self.do("Esquecendo o iPhone", lambda: self.link.console.command("bluetooth esquecer"), lambda _: "iPhone esquecido.")

    def forget_network(self):
        slot = self.slot.current() + 1
        name = saved_networks(self.state or {})[slot - 1]
        if not name or not messagebox.askyesno("Esquecer rede", f"Apagar {name} do relógio?"):
            return

        def job():
            self.link.console.store(f"ssid{slot}", "")
            self.link.console.store(f"pass{slot}", "")
            self.restart()
        self.do(f"Apagando {name}", job, lambda _: f"{name} apagada.")

    def save_gateway(self):
        args = argparse.Namespace(url=self.url.get().strip(), cert=self.cert.get().strip() or None,
                                  tokens=self.tokens.get().strip() or None, person=self.person.get().strip() or None,
                                  device=(self.state or {}).get("dispositivo", "pulso-01"))
        typed = self.token.get()
        self.token.set("")
        if not args.tokens and not typed:
            self.say("Escolha o arquivo de tokens do gateway, ou cole um token.", GOLD)
            return

        def job():
            sw.setup_gateway(self.link.console, args, secret=lambda _: typed)
            self.restart()
        self.do("Gravando o gateway", job, lambda _: "Gateway e token gravados. O token anterior desta pessoa deixou de valer."
                if args.tokens else "Gateway e token gravados.")

    def search(self):
        def done(manifest):
            self.release = manifest
            if not manifest:
                return "Ainda não há versão publicada no GitHub."
            return f"Última versão no GitHub: {manifest['version']}."
        self.do("Consultando o GitHub", wf.latest_release, done)

    def flash(self, title, action, final):
        """Solta a porta, grava e espera o relógio voltar."""
        def job():
            name = self.link.open()
            if not name:
                raise sw.WatchError("conecte o relógio no USB")
            if self.link.demo:
                for i in range(21):
                    self.progress(i / 20)
                    time.sleep(0.05)
                return None
            self.link.close()
            return action(wf.Flasher(name, self.progress))
        self.do(title, job, lambda _: final)

    def install_release(self):
        manifest = self.release
        if not messagebox.askyesno("Atualizar", f"Gravar a versão {manifest['version']} no relógio?\n\n"
                                   "O Wi-Fi e o token continuam gravados. Não tire o cabo."):
            return

        def action(flasher):
            flasher.write(wf.update_plan(wf.fetch_image(manifest)))
            state = self.link.wait_back()
            if state.get("versao") != manifest["version"]:
                raise sw.WatchError(f"o relógio voltou na versão {state.get('versao')}, e não na {manifest['version']}")
        self.flash(f"Gravando a versão {manifest['version']}", action, f"Versão {manifest['version']} no relógio.")

    def install_local(self):
        files, first = wf.local_build(), not self.state
        if not files:
            self.say("Não há firmware compilado: rode pio run -d firmware.", GOLD)
            return
        text = "Gravar no relógio o firmware compilado neste computador? Não tire o cabo."
        if first:
            text = ("Primeira instalação.\n\nAntes de gravar, guardo uma cópia completa do que veio de fábrica "
                    f"em {self.backup.name}. Leva alguns minutos. Não tire o cabo.\n\nContinuar?")
        if not messagebox.askyesno("Instalar", text):
            return

        def action(flasher):
            factory = first and self.link.is_factory()
            self.link.close()
            if factory:
                flasher.install(files, self.backup)
            else:
                flasher.write(wf.update_plan(files["firmware"].read_bytes()))
            self.link.wait_back()
        self.flash("Guardando a cópia de fábrica e instalando" if first else "Gravando", action, "Firmware instalado.")

    def save_factory(self):
        self.flash("Guardando a cópia de fábrica", lambda f: f.backup(self.backup), f"Cópia guardada em {self.backup}")

    def restore_factory(self):
        if messagebox.askyesno("Voltar para a fábrica", "Apagar tudo do relógio, inclusive Wi-Fi e token, e voltar ao "
                               "firmware que veio de fábrica?", icon="warning", default="no"):
            self.flash("Voltando para a fábrica", lambda f: f.restore(self.backup), "O relógio voltou ao que era de fábrica.")

    def test_all(self):
        def done(results):
            self.report.configure(text="\n".join(f"{'✓' if ok else '✗'}  {name}: {detail}" for name, ok, detail in results))
            bad = [name for name, ok, _ in results if not ok]
            return "Tudo passou." if not bad else "Precisa de atenção: " + ", ".join(bad) + "."
        self.report.configure(text="")
        self.do("Testando bateria, hora, movimento, assinatura, Wi-Fi, internet e memória", lambda: check_all(self.link.console), done)

    def test_colors(self):
        self.do("Olhe para o relógio", lambda: self.link.console.command("cores", timeout=15),
                lambda _: "Você deve ter visto vermelho, verde, azul, branco e preto, sem manchas nem linhas.")

    def test_vibration(self):
        self.do("Vibrando", lambda: self.link.console.command("vibrar"), lambda _: "Você deve ter sentido uma vibração longa.")

    def test_presses(self):
        parts = {"toques": "tela", "botao_lateral": "botão lateral", "botao_liga": "botão de ligar"}

        def job():
            before, missing = info(self.link.console), list(parts)
            end = time.monotonic() + 15
            while missing and time.monotonic() < end:
                time.sleep(0.3)
                now = info(self.link.console)
                missing = [p for p in missing if now.get(p) == before.get(p)]
            if missing:
                raise sw.WatchError("não senti: " + ", ".join(parts[p] for p in missing))
        self.do("Em 15 segundos: toque na tela e aperte os dois botões", job, lambda _: "Tela e os dois botões respondem.")

    def test_tone(self):
        self.do("Tocando", lambda: self.link.console.command("tom"), lambda _: "Você deve ter ouvido 1 segundo de apito.")

    def test_mic(self):
        out = Path(tempfile.gettempdir()) / "invi-watch-microfone.wav"

        def job():
            return sw.record(self.link.console, out)

        def done(result):
            peak, verdict = result
            if sys.platform == "win32":
                import winsound
                winsound.PlaySound(str(out), winsound.SND_FILENAME | winsound.SND_ASYNC)
            return f"Microfone: pico {peak}%, {verdict}. Tocando a gravação."
        self.do("Fale agora, por 3 segundos", job, done)

    # ---- Tela.
    def say(self, text, color=INK):
        self.status.configure(text=text, fg=color)

    def bar(self, fraction):
        self.meter.set(fraction)

    def refresh(self):
        s = self.state
        color, title = (MUTED, "Conecte o relógio no USB") if s is None else (GOLD, "Relógio sem o nosso firmware") \
            if not s else (GREEN, "Relógio conectado")
        self.light.configure(fg=color)
        self.title.configure(text=title)
        s = s or {}
        rows = {"Versão": s.get("versao", "—"),
                "Bateria": "—" if s.get("bateria", "-1") == "-1" else s["bateria"] + "%" + (
                    ", carregando" if s.get("carregando") == "sim" else ""),
                "Wi-Fi": signal(s.get("wifi", "")),
                "Gateway": {"sim": "conectado", "nao": "sem conexão", "recusado": "token recusado"}.get(s.get("conectado"), "—"),
                "Token": {"sim": "gravado", "nao": "falta gravar"}.get(s.get("token"), "—"),
                "iPhone": {"pareando": "esperando o código", "aguardando": "pareado, fora de alcance", "desligado": "não pareado",
                           "conectado": "conectado" + (", com avisos" if s.get("avisos_iphone") == "sim" else "")}.get(s.get("bluetooth"), "—")}
        for name, value in rows.items():
            self.values[name].configure(text=value)
        if s and not self.touched:
            self.touched = True
            self.volume.set(int(s.get("volume", 80)))
            self.mic.set(int(s.get("microfone", 18)))
            self.url.set(self.url.get() or gateway_url(s))
            for key, field in self.body.items():
                field.set(s.get(key, ""))
            self.raise_on.set(s.get("levantar") != "nao")
        self.steps.configure(text=health_text(s))
        slot = self.slot.current()
        self.slot["values"] = [f"{i}: {name or 'livre'}" for i, name in enumerate(saved_networks(s), 1)]
        self.slot.current(max(slot, 0))
        ours, cable = bool(self.state), self.state is not None
        r = self.release
        newer = bool(r and is_newer(r["version"], s.get("versao", "")))
        self.news.configure(text="Procure para saber se há versão nova." if not r else
                            f"Versão {r['version']}" + ("" if newer else " (o relógio já está nela ou em uma mais nova)")
                            + (f"\n{r['notes']}" if r.get("notes") else ""))
        self.local.configure(text="Instalar pela primeira vez" if cable and not ours else "Gravar o que compilei")
        allow = {"picture": "imagem" in s, "has_picture": s.get("imagem") == "sim", "sound": "som" in s, "has_sound": s.get("som") == "sim", "ours": ours, "cable": cable, "always": True, "newer": ours and newer,
                 "backup": cable and not ours and not self.backup.exists(), "restore": cable and wf.check_backup(self.backup)}
        for button, need in self.buttons:
            button.configure(state="normal" if allow[need] and not self.busy else "disabled")

    def button(self, parent, text, command, need="ours", main=False):
        b = tk.Button(parent, text=text, command=command, relief="flat", bd=0, padx=16, pady=8, cursor="hand2",
                      font=("Segoe UI Semibold", 10), bg=GREEN if main else LINE, fg=BG if main else INK,
                      activebackground="#61e058" if main else "#28394a", activeforeground=BG if main else INK,
                      disabledforeground="#51616f" if not main else "#0c5207")
        self.buttons.append((b, need))
        return b

    def label(self, parent, text, color=INK, size=10, **more):
        return tk.Label(parent, text=text, bg=parent["bg"], fg=color, font=("Segoe UI", size), anchor="w", justify="left", **more)

    def entry(self, parent, variable, width=44, secret=False):
        return tk.Entry(parent, textvariable=variable, width=width, show="•" if secret else "", relief="flat", bg=LINE, fg=INK,
                        insertbackground=GREEN, font=("Segoe UI", 11), highlightthickness=1, highlightbackground=LINE,
                        highlightcolor=GREEN)

    def slider(self, parent, row, text, low, high, action, pady):
        self.label(parent, text).grid(row=row, column=0, sticky="w", pady=pady)
        box = tk.Frame(parent, bg=PANEL)
        box.grid(row=row, column=1, sticky="ew", padx=16, pady=pady)
        value = tk.IntVar()
        self.label(box, "", INK, 11, width=4, textvariable=value).pack(side="right", padx=(12, 0))
        tk.Scale(box, from_=low, to=high, orient="horizontal", variable=value, showvalue=False, bg=GREEN, troughcolor=LINE,
                 activebackground="#61e058", highlightthickness=0, bd=0, width=12, sliderlength=22, sliderrelief="flat"
                 ).pack(side="left", fill="x", expand=True)
        self.button(parent, "Aplicar", action).grid(row=row, column=2, sticky="ew", pady=pady)
        return value

    def tab(self, title):
        page = tk.Frame(self.stack, bg=PANEL, padx=24, pady=20)
        page.columnconfigure(1, weight=1)
        page.grid(row=0, column=0, sticky="nsew")
        choose = tk.Button(self.tabs, text=title, relief="flat", bd=0, padx=16, pady=8, cursor="hand2", bg=BG, fg=MUTED,
                           activebackground=PANEL, activeforeground=GREEN, font=("Segoe UI Semibold", 10),
                           command=lambda: self.open_tab(title))
        choose.pack(side="left")
        self.pages[title] = (page, choose)
        return page

    def open_tab(self, title):
        for name, (page, choose) in self.pages.items():
            choose.configure(bg=PANEL if name == title else BG, fg=GREEN if name == title else MUTED)
            if name == title:
                page.tkraise()

    def pick(self, variable, title, kinds):
        name = filedialog.askopenfilename(title=title, filetypes=kinds)
        if name:
            variable.set(name)

    def build(self, tokens, person):
        root, self.buttons, self.values, self.touched = self.root, [], {}, False
        root.title("Invi Watch")
        root.configure(bg=BG)
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure("TCombobox", fieldbackground=LINE, background=LINE, foreground=INK, arrowcolor=GREEN,
                        bordercolor=LINE, lightcolor=LINE, darkcolor=LINE, padding=6)
        style.map("TCombobox", fieldbackground=[("readonly", LINE)], foreground=[("readonly", INK)])
        root.option_add("*TCombobox*Listbox.background", LINE)
        root.option_add("*TCombobox*Listbox.foreground", INK)

        foot = tk.Frame(root, bg=BG, padx=24, pady=12)
        foot.pack(side="bottom", fill="x")
        self.meter = Meter(foot)
        self.meter.pack(fill="x", pady=(0, 8))
        self.status = self.label(foot, "Procurando o relógio...", MUTED, 11, wraplength=self.px(780), height=2)
        self.status.configure(anchor="nw")
        self.status.pack(fill="x")

        side = tk.Frame(root, bg=BG, padx=24, pady=22)
        side.pack(side="left", fill="y")
        tk.Frame(side, bg=BG, width=self.px(180), height=1).pack()  # largura fixa
        tk.Label(side, text="INVI WATCH", bg=BG, fg=GREEN, font=("Consolas", 18, "bold"), anchor="w").pack(fill="x")
        head = tk.Frame(side, bg=BG)
        head.pack(fill="x", pady=(10, 18))
        self.light = tk.Label(head, text="●", bg=BG, fg=MUTED, font=("Segoe UI", 11))
        self.light.pack(side="left", anchor="n")
        self.title = self.label(head, "", INK, 11, wraplength=self.px(150))
        self.title.pack(side="left", padx=6)
        for name in ("Versão", "Bateria", "Wi-Fi", "Gateway", "Token", "iPhone"):
            self.label(side, name, MUTED, 9).pack(fill="x")
            self.values[name] = self.label(side, "—", INK, 11, wraplength=self.px(180))
            self.values[name].pack(fill="x", pady=(0, 10))

        body = tk.Frame(root, bg=BG)
        body.pack(fill="both", expand=True, padx=(0, 24), pady=(22, 0))
        self.tabs, self.pages = tk.Frame(body, bg=BG), {}
        self.tabs.pack(fill="x")
        self.stack = tk.Frame(body, bg=PANEL)
        self.stack.pack(fill="both", expand=True)
        self.stack.rowconfigure(0, weight=1)
        self.stack.columnconfigure(0, weight=1)

        p = self.tab("Relógio")
        self.volume = self.slider(p, 0, "Volume da voz", 0, 100, self.set_volume, 0)
        self.mic = self.slider(p, 1, "Microfone (dB)", 0, 40, self.set_mic, (14, 0))
        self.message = tk.StringVar()
        self.label(p, "Mensagem").grid(row=2, column=0, sticky="w", pady=(28, 0))
        self.entry(p, self.message, 34).grid(row=2, column=1, sticky="ew", padx=16, pady=(28, 0), ipady=6)
        self.button(p, "Mostrar", self.send_message).grid(row=2, column=2, sticky="ew", pady=(28, 0))
        self.label(p, "Aparece na tela com uma vibração, como um aviso.", MUTED, 9).grid(row=3, column=1, sticky="w", padx=16, pady=4)
        self.label(p, "Tela parada").grid(row=4, column=0, sticky="w", pady=(28, 0))
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=4, column=1, columnspan=2, sticky="w", padx=16, pady=(28, 0))
        self.button(row, "Pôr uma imagem", self.put_picture, need="picture").pack(side="left")
        self.button(row, "Para pouca bateria", lambda: self.put_picture(low=True), need="has_picture").pack(side="left", padx=10)
        self.button(row, "Tirar", self.remove_picture, need="has_picture").pack(side="left")
        self.button(row, "Ver em vermelho", self.show_red, need="picture").pack(side="left", padx=10)
        self.label(p, "A hora fica em cima da imagem. Sem toque, a tela apaga em 2 minutos.", MUTED, 9).grid(
            row=5, column=1, columnspan=2, sticky="w", padx=16, pady=4)
        self.label(p, "Som da animação").grid(row=6, column=0, sticky="w", pady=(20, 0))
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=6, column=1, columnspan=2, sticky="w", padx=16, pady=(20, 0))
        self.button(row, "Pôr um som", self.put_sound, need="sound").pack(side="left")
        self.button(row, "Ouvir", lambda: self.do("Tocando", lambda: self.link.console.command("som"), lambda _: "Tocou no relógio."),
                    need="has_sound").pack(side="left", padx=10)
        self.button(row, "Tirar", self.remove_sound, need="has_sound").pack(side="left")
        self.label(p, "Toca a cada toque na imagem, no volume da voz. De um arquivo longo, usa só o primeiro som.", MUTED, 9).grid(
            row=7, column=1, columnspan=2, sticky="w", padx=16, pady=4)
        self.button(p, "Reiniciar o relógio", lambda: self.do("Reiniciando", self.restart, lambda _: "O relógio voltou.")
                    ).grid(row=8, column=0, columnspan=3, sticky="w", pady=(28, 0))

        p = self.tab("Saúde")
        self.label(p, "Passos", GREEN, 11).grid(row=0, column=0, sticky="w")
        self.steps = self.label(p, "", INK, 11, wraplength=self.px(560))
        self.steps.grid(row=1, column=0, columnspan=3, sticky="w", pady=(8, 18))
        self.body = {}
        for row, (key, name) in enumerate((("altura", "Altura (cm)"), ("peso", "Peso (kg)"), ("meta", "Meta de passos")), 2):
            self.body[key] = tk.StringVar()
            self.label(p, name).grid(row=row, column=0, sticky="w", pady=4)
            self.entry(p, self.body[key], 10).grid(row=row, column=1, sticky="w", padx=16, pady=4, ipady=5)
        self.raise_on = tk.BooleanVar(value=True)
        tk.Checkbutton(p, text="Acender a tela ao levantar o pulso", variable=self.raise_on, bg=PANEL, fg=INK, selectcolor=LINE,
                       activebackground=PANEL, activeforeground=INK, font=("Segoe UI", 10), bd=0, highlightthickness=0
                       ).grid(row=5, column=0, columnspan=3, sticky="w", pady=(10, 14))
        self.button(p, "Gravar", self.save_health, main=True).grid(row=6, column=0, sticky="w")
        self.label(p, "Sem o iPhone, distância e calorias são estimativas a partir dos passos, da altura e do peso.\n"
                   "Para vir do app Saúde: docs/SAUDE-IPHONE.md. O relógio não tem sensor de batimentos nem de oxigênio.", MUTED, 9
                   ).grid(row=7, column=0, columnspan=3, sticky="w", pady=(16, 0))

        p = self.tab("Bateria")
        p.columnconfigure(0, weight=1)
        p.rowconfigure(2, weight=1)
        self.label(p, "Última vez fora do cabo", GREEN, 11).grid(row=0, column=0, sticky="w")
        self.use = self.label(p, "", INK, 10, wraplength=self.px(560))
        self.use.grid(row=1, column=0, sticky="w", pady=(8, 14))
        self.chart = DiaryChart(p, self.px)
        self.chart.grid(row=2, column=0, sticky="nsew")
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=3, column=0, sticky="ew", pady=(14, 0))
        self.button(row, "Abrir a planilha", self.open_diary, need="always").pack(side="left")
        self.label(row, "O relógio anota a cada 5 minutos e guarda uma semana.\nConectou o cabo, as anotações vêm para cá.", MUTED, 9
                   ).pack(side="left", padx=16)
        self.show_diary()

        p = self.tab("Conexão")
        self.password, self.url, self.cert, self.tokens, self.person, self.token = (tk.StringVar() for _ in range(6))
        self.tokens.set(tokens)
        self.person.set(person)
        self.label(p, "Wi-Fi", GREEN, 11).grid(row=0, column=0, sticky="w")
        self.slot = ttk.Combobox(p, state="readonly", width=26)
        self.slot.grid(row=0, column=1, sticky="w", padx=16)
        self.button(p, "Esquecer", self.forget_network).grid(row=0, column=2, sticky="ew", pady=3)
        self.label(p, "Rede").grid(row=1, column=0, sticky="w", pady=8)
        self.network = ttk.Combobox(p, state="readonly", width=40)
        self.network.grid(row=1, column=1, sticky="ew", padx=16)
        self.button(p, "Procurar", self.scan).grid(row=1, column=2, sticky="ew", pady=3)
        self.label(p, "Senha").grid(row=2, column=0, sticky="w")
        self.entry(p, self.password, 30, secret=True).grid(row=2, column=1, sticky="ew", padx=16, ipady=5)
        self.button(p, "Gravar rede", self.save_network, main=True).grid(row=2, column=2, sticky="ew", pady=3)
        self.button(p, "Usar a rede deste computador", self.use_pc_network).grid(row=3, column=1, sticky="w", padx=16, pady=(6, 0))
        self.label(p, "Gateway", GREEN, 11).grid(row=4, column=0, sticky="w", pady=(22, 6))
        for row, (name, variable, action) in enumerate((
                ("Endereço", self.url, None),
                ("Certificado", self.cert, lambda: self.pick(self.cert, "Certificado do gateway", [("Certificado", "*.pem")])),
                ("Tokens", self.tokens, lambda: self.pick(self.tokens, "Arquivo de tokens do gateway", [("JSON", "*.json")])),
                ("Pessoa", self.person, None)), 5):
            self.label(p, name).grid(row=row, column=0, sticky="w", pady=3)
            self.entry(p, variable, 30).grid(row=row, column=1, sticky="ew", padx=16, pady=3, ipady=4)
            if action:
                self.button(p, "Escolher", action, need="always").grid(row=row, column=2, sticky="ew", pady=3)
        self.label(p, "ou um token").grid(row=9, column=0, sticky="w", pady=3)
        self.entry(p, self.token, 30, secret=True).grid(row=9, column=1, sticky="ew", padx=16, pady=3, ipady=4)
        self.button(p, "Gravar gateway", self.save_gateway, main=True).grid(row=9, column=2, sticky="ew", pady=3)
        self.label(p, "Certificado só na rede local (tls://). Pela Cloudflare (wss://), deixe em branco.", MUTED, 9
                   ).grid(row=10, column=0, columnspan=3, sticky="w", pady=(4, 0))

        p = self.tab("iPhone")
        self.label(p, "Bluetooth", GREEN, 11).grid(row=0, column=0, sticky="w")
        self.label(p, "Mostra no pulso os avisos do iPhone. A internet do relógio continua vindo do Wi-Fi ou do Acesso Pessoal.",
                   INK, 11, wraplength=self.px(500)).grid(row=1, column=0, columnspan=3, sticky="w", pady=(8, 14))
        self.label(p, "1.  Clique em Parear iPhone.\n2.  No iPhone, abra Ajustes > Bluetooth e toque em Invi Watch.\n"
                   "3.  Digite no iPhone o código de 6 números que aparece no relógio.\n4.  Aceite receber as notificações.",
                   INK, 11, wraplength=self.px(500)).grid(row=2, column=0, columnspan=3, sticky="w")
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=3, column=0, columnspan=3, sticky="w", pady=(18, 8))
        self.button(row, "Parear iPhone", self.pair_iphone, main=True).pack(side="left")
        self.button(row, "Esquecer iPhone", self.forget_iphone).pack(side="left", padx=10)
        self.label(p, "Fora destes 2 minutos ninguém encontra o relógio. O código muda a cada tentativa, e só um iPhone fica pareado.",
                   MUTED, 9, wraplength=self.px(500)).grid(row=4, column=0, columnspan=3, sticky="w")

        p = self.tab("Atualização")
        self.label(p, "GitHub", GREEN, 11).grid(row=0, column=0, sticky="w")
        self.news = self.label(p, "", INK, 11, wraplength=self.px(500))
        self.news.grid(row=1, column=0, columnspan=3, sticky="w", pady=(8, 12))
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=2, column=0, columnspan=3, sticky="w")
        self.button(row, "Procurar versão nova", self.search, need="always").pack(side="left")
        self.button(row, "Atualizar pelo cabo", self.install_release, need="newer", main=True).pack(side="left", padx=10)
        self.label(p, "Fora do cabo, o relógio procura sozinho e pergunta na tela.", MUTED, 9).grid(
            row=3, column=0, columnspan=3, sticky="w", pady=(8, 0))
        self.label(p, "Este computador", GREEN, 11).grid(row=4, column=0, sticky="w", pady=(28, 10))
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=5, column=0, columnspan=3, sticky="w")
        self.local = self.button(row, "Gravar o que compilei", self.install_local, need="cable")
        self.local.pack(side="left")
        self.label(p, "Firmware de fábrica", GREEN, 11).grid(row=6, column=0, columnspan=2, sticky="w", pady=(28, 10))
        row = tk.Frame(p, bg=PANEL)
        row.grid(row=7, column=0, columnspan=3, sticky="w")
        self.button(row, "Guardar uma cópia", self.save_factory, need="backup").pack(side="left")
        self.button(row, "Voltar para a fábrica", self.restore_factory, need="restore").pack(side="left", padx=10)

        p = self.tab("Testes")
        for i, (name, text, action) in enumerate((
                ("Automáticos", "Bateria, hora, movimento, assinatura, Wi-Fi, internet e memória. Leva até 1 minuto.", self.test_all),
                ("Cores da tela", "Mostra vermelho, verde, azul, branco e preto.", self.test_colors),
                ("Toque e botões", "Espera um toque na tela e um aperto em cada botão.", self.test_presses),
                ("Vibração", "Uma vibração longa.", self.test_vibration),
                ("Alto-falante", "Toca um apito de 1 segundo.", self.test_tone),
                ("Microfone", "Grava 3 segundos no relógio e toca aqui no computador.", self.test_mic))):
            top = (0 if not i else 10, 0)
            self.label(p, name, INK, 11).grid(row=i * 2, column=0, sticky="w", pady=top)
            self.label(p, text, MUTED, 9).grid(row=i * 2 + 1, column=0, columnspan=2, sticky="w")
            self.button(p, "Testar", action, main=not i).grid(row=i * 2, column=2, rowspan=2, sticky="e", pady=top)
        self.report = self.label(p, "", INK, 10, height=7)
        self.report.configure(anchor="nw")
        self.report.grid(row=12, column=0, columnspan=3, sticky="w", pady=(14, 0))
        self.open_tab("Relógio")
        self.refresh()
        root.update_idletasks()           # o tamanho sai do conteúdo, em qualquer escala de tela
        root.minsize(max(root.winfo_reqwidth(), self.px(860)), root.winfo_reqheight())

    def px(self, points):
        """Medida que acompanha a escala da tela."""
        return round(points * self.root.winfo_fpixels("1i") / 96)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--demo", action="store_true", help="relógio de mentira: nada é gravado em aparelho nenhum")
    ap.add_argument("--port", help="porta serial (ex.: COM5); sem isso, procura o relógio")
    ap.add_argument("--tokens", default="", help="arquivo de tokens do gateway")
    ap.add_argument("--person", default="")
    args = ap.parse_args(argv)
    if sys.platform == "win32":           # sem isto o Windows amplia a janela e ela fica borrada
        import ctypes
        ctypes.windll.user32.SetProcessDPIAware()
    root = tk.Tk()
    App(root, Link(args.port, args.demo), args.tokens, args.person, notes=None if args.demo else DIARY)
    root.mainloop()


if __name__ == "__main__":
    main()
