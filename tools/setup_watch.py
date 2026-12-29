"""Configura e testa o relógio pelo cabo USB.

  python tools/setup_watch.py info
  python tools/setup_watch.py wifi                       o relógio lista as redes que ELE vê; você escolhe
  python tools/setup_watch.py gateway --url wss://relogio.seudominio.com/watch --tokens ARQUIVO --person bruno
  python tools/setup_watch.py gateway --url tls://192.168.0.10:8443 --cert certs/gateway.pem
  python tools/setup_watch.py test                       assinatura, alto-falante e microfone
  python tools/setup_watch.py update                     procura versão nova no GitHub agora

Senhas e tokens são pedidos sem aparecer na tela, vão direto para a memória do relógio e nunca são
lidos de volta. Com --tokens/--person o token é criado aqui, só o hash fica no arquivo do gateway e
ele não aparece em lugar nenhum. Sem isso, usa a variável WATCH_TOKEN ou pergunta.

Precisa do pyserial (já vem junto com o PlatformIO).
"""

import argparse
import array
import base64
import getpass
import os
import sys
import time
import wave
from pathlib import Path
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parent.parent
SLOTS = 3


class WatchError(Exception):
    pass


class LinePort:
    """Lê a porta serial em blocos. O readline do pyserial lê um byte por vez, e a fila de 4 KB do Windows
    transborda no meio de uma resposta longa (a gravação do microfone)."""

    def __init__(self, port):
        self.port, self.pending = port, b""

    def readline(self):
        """Uma linha inteira, ou b"" se o tempo da porta acabou; o pedaço que já veio fica para a próxima."""
        while b"\n" not in self.pending:
            data = self.port.read(max(self.port.in_waiting, 1))
            if not data:
                return b""
            self.pending += data
        line, _, self.pending = self.pending.partition(b"\n")
        return line + b"\n"

    def write(self, data):
        return self.port.write(data)

    def drain(self):
        """Joga fora o que já chegou. O relógio leva uns segundos para ligar e responde depois às perguntas de que
        já desistimos; sem isto, cada resposta velha valeria para a pergunta seguinte."""
        self.pending = b""
        self.port.reset_input_buffer()

    def close(self):
        self.port.close()


class Console:
    """Fala com firmware/src/settings.cpp: uma linha por comando, resposta terminada em ok ou erro."""

    def __init__(self, port):
        self.port = port

    def command(self, line, timeout=10):
        if hasattr(self.port, "drain"):
            self.port.drain()
        self.port.write(line.encode("ascii") + b"\n")
        lines, end = [], time.monotonic() + timeout
        while time.monotonic() < end:
            text = self.port.readline().decode("utf-8", "replace").strip()
            if text == "ok":
                return lines
            if text.startswith("erro"):
                raise WatchError(f"o relógio recusou {line.split(' ')[0]!r}: {text}")
            if text:
                lines.append(text)
        raise WatchError("o relógio não respondeu. Ele está ligado, com este firmware e sem outro programa na porta?")

    def store(self, key, value):
        self.command(f"gravar {key} {str(value).encode('utf-8').hex()}")

    def info(self):
        return dict(line.split("=", 1) for line in self.command("info") if "=" in line)

    def networks(self):
        best = {}
        for line in self.command("redes", timeout=30):
            parts = line.split(" ")
            if parts[0] == "rede" and len(parts) == 3 and parts[2]:
                name, power = bytes.fromhex(parts[2]).decode("utf-8", "replace"), int(parts[1])
                best[name] = max(power, best.get(name, -999))
        return sorted(best.items(), key=lambda item: -item[1])


def open_port(name=None):
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        sys.exit("Falta o pyserial. Use o Python do PlatformIO ou: pip install pyserial")
    if not name:
        found = [p.device for p in list_ports.comports() if p.vid == 0x303A]  # Espressif
        if len(found) != 1:
            sys.exit("Relógio não encontrado no USB (o cabo é de dados?)." if not found else
                     f"Mais de um aparelho: escolha com --port ({', '.join(found)})")
        name = found[0]
    port = serial.Serial(None, 115200, timeout=0.5)
    port.port, port.dtr, port.rts = name, False, False   # estes sinais reiniciam o ESP32-S3 pelo USB
    port.open()
    port.reset_input_buffer()
    return LinePort(port)


def parse_url(url):
    """'wss://nome/watch' ou 'tls://ip:8443' -> (host, porta, caminho)."""
    u = urlsplit(url)
    if u.scheme not in ("wss", "tls") or not u.hostname:
        raise WatchError("use wss://nome/watch (Cloudflare) ou tls://ip:porta (rede local)")
    if u.scheme == "wss":
        return u.hostname, u.port or 443, u.path if len(u.path) > 1 else "/watch"
    return u.hostname, u.port or 8443, ""


def setup_wifi(console, ask=input, secret=getpass.getpass):
    print("O relógio está procurando redes (no iPhone, deixe a tela Acesso Pessoal aberta)...")
    networks = console.networks()
    if not networks:
        raise WatchError("nenhuma rede encontrada. O relógio só usa 2,4 GHz: no iPhone ligue Maximizar Compatibilidade.")
    for i, (name, power) in enumerate(networks, 1):
        print(f"  {i:2}  {name}  ({power} dBm)")
    slot = 0
    while slot < SLOTS:
        choice = ask(f"Rede {slot + 1} de até {SLOTS} (número, ou Enter para terminar): ").strip()
        if not choice:
            break
        if not choice.isdigit() or not 1 <= int(choice) <= len(networks):
            print("  número inválido")
            continue
        name = networks[int(choice) - 1][0]
        password = secret(f"  Senha de {name}: ")
        slot += 1
        console.store(f"ssid{slot}", name)
        console.store(f"pass{slot}", password)
    if not slot:
        print("Nada mudou.")
        return False
    for empty in range(slot + 1, SLOTS + 1):
        console.store(f"ssid{empty}", "")
        console.store(f"pass{empty}", "")
    return True


def setup_gateway(console, args, secret=getpass.getpass):
    host, port, path = parse_url(args.url)
    if not path and not args.cert:
        raise WatchError("na rede local informe --cert: o relógio confia exatamente nesse certificado")
    cert = Path(args.cert).read_text(encoding="ascii") if args.cert else ""
    if cert and ("BEGIN CERTIFICATE" not in cert or "PRIVATE KEY" in cert):
        raise WatchError("--cert deve ser só o certificado (gateway.pem), nunca a chave")
    if args.tokens:
        if not args.person:
            raise WatchError("informe --person junto com --tokens")
        sys.path.insert(0, str(ROOT))
        from watchgw.auth import TokenAuth
        auth = TokenAuth(path=args.tokens)
        auth.revoke(args.person)          # um relógio por pessoa: o token antigo deixa de valer
        token = auth.add(args.person)
    else:
        token = os.environ.get("WATCH_TOKEN") or secret("Token do gateway: ")
    if not token:
        raise WatchError("sem token não há conexão")
    for key, value in (("host", host), ("port", port), ("path", path), ("cert", cert), ("token", token),
                       ("device", args.device)):
        console.store(key, value)
    if args.tokens:
        print("Token novo gravado no relógio. O gateway passa a aceitá-lo na hora; o anterior deixou de valer.")


def record(console, out):
    """Grava 3 segundos do microfone do relógio em `out`. Devolve (pico em %, veredito)."""
    lines = console.command("microfone", timeout=60)
    try:
        pcm = b"".join(base64.b64decode(line[4:], validate=True) for line in lines if line.startswith("pcm "))
    except ValueError:
        pcm = None
    if pcm is None or f"gravado {len(pcm)}" not in lines:
        raise WatchError("a gravação chegou incompleta pelo USB. Tente de novo; se repetir, troque o cabo ou a porta.")
    samples = array.array("h", pcm)
    peak = max((abs(s) for s in samples), default=0)
    with wave.open(str(out), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(16000)
        w.writeframes(pcm)
    verdict = ("mudo" if peak < 200 else "baixo: aumente o microfone" if peak < 3000 else
               "estourando: diminua o microfone" if peak >= 32000 else "bom")
    return peak * 100 // 32767, verdict


def bench(console, out, ask=input):
    """Testes de bancada. Devolve True se tudo passou."""
    console.command("assinatura", timeout=20)
    print("assinatura das atualizações: ok")
    console.command("tom")
    heard = ask("Você ouviu um apito de 1 segundo? (s/n) ").strip().lower().startswith("s")
    ask("Agora o microfone. Aperte Enter e fale por 3 segundos: ")
    peak, verdict = record(console, out)
    print(f"microfone: pico {peak}% ({verdict}). Ouça em {out}")
    return heard and not verdict.startswith(("mudo", "estourando"))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="porta serial (ex.: COM5); sem isso, procura o relógio")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("wifi")
    g = sub.add_parser("gateway")
    g.add_argument("--url", required=True)
    g.add_argument("--cert")
    g.add_argument("--tokens", help="arquivo de tokens do gateway: cria o token e grava só no relógio")
    g.add_argument("--person")
    g.add_argument("--device", default="pulso-01")
    v = sub.add_parser("volume")
    v.add_argument("--voice", type=int, help="volume da voz, 0 a 100")
    v.add_argument("--mic", type=int, help="ganho do microfone em dB, 0 a 40")
    t = sub.add_parser("test")
    t.add_argument("--out", default="microfone.wav")
    sub.add_parser("update")
    sub.add_parser("erase", help="apaga Wi-Fi, gateway e token do relógio")
    args = ap.parse_args(argv)
    console = Console(open_port(args.port))
    try:
        restart = args.cmd in ("wifi", "gateway", "volume", "erase")
        if args.cmd == "wifi":
            restart = setup_wifi(console)
        elif args.cmd == "gateway":
            setup_gateway(console, args)
        elif args.cmd == "volume":
            for key, value in (("volume", args.voice), ("mic", args.mic)):
                if value is not None:
                    console.store(key, value)
        elif args.cmd == "erase":
            console.command("apagar")
        elif args.cmd == "test":
            return 0 if bench(console, args.out) else 1
        elif args.cmd == "update":
            console.command("atualizar")
            print("O relógio vai procurar agora. Se houver versão nova, ele pergunta na tela.")
        if args.cmd == "info":
            for key, value in console.info().items():
                print(f"{key:15} {value}")
        if restart:
            console.command("reiniciar")
            print("Gravado. O relógio está reiniciando.")
    except WatchError as exc:
        print(f"Não deu certo: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
