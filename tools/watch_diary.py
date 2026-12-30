"""O diário do relógio: bateria e uso a cada 5 minutos (firmware/lib/watchproto/journal.h), lido pelo cabo.

O relógio guarda uma semana. Aqui tudo se junta numa planilha em logs/, que fica só neste computador.
"""

import csv
import time
from pathlib import Path
from typing import NamedTuple

FIELDS = ("numero", "hora", "milivolts", "bateria", "sinais", "segundos", "tela", "toques", "avisos", "pulso", "passos", "wifi", "motivo")
CABLE, WIFI, PHONE, STARTED = 1, 2, 4, 8
GAP = 15 * 60          # sem anotação por mais que isto, ele estava desligado
REASONS = {1: "foi ligado", 3: "reinício pedido", 4: "falha no programa", 5: "travou", 6: "travou", 7: "travou", 9: "a energia caiu", 11: "pelo cabo USB"}


class Entry(NamedTuple):
    seq: int
    time: int
    millivolts: int
    percent: int
    flags: int
    seconds: int
    lit: int
    touches: int
    notices: int
    raises: int
    steps: int
    wifi: int
    reason: int


class Diary:
    def __init__(self, path=None):
        self.path, self.entries = Path(path) if path else None, []
        if self.path and self.path.exists():
            with self.path.open(encoding="utf-8", newline="") as f:
                self.entries = [Entry(*(int(row[name]) for name in FIELDS)) for row in csv.DictReader(f, delimiter=";")]

    def after(self, newest):
        """A partir de que número pedir. Se o relógio está atrás de nós, a área dele foi apagada e ele recomeçou."""
        last = self.entries[-1].seq if self.entries else 0
        return last if newest >= last else 0

    def add(self, lines):
        new = [Entry(*map(int, line[7:].split(","))) for line in lines if line.startswith("diario=")]
        known = {(e.seq, e.time) for e in self.entries}
        new = [e for e in new if (e.seq, e.time) not in known]
        self.entries += new
        if new and self.path:
            self.save(self.path)
        return len(new)

    def save(self, path):
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        draft = path.with_suffix(".novo")
        with draft.open("w", encoding="utf-8", newline="") as f:
            out = csv.writer(f, delimiter=";")
            out.writerow((*FIELDS, "quando"))
            for e in self.entries:
                out.writerow((*e, time.strftime("%d/%m/%Y %H:%M:%S", time.localtime(e.time)) if e.time else ""))
        draft.replace(path)

    def off_cable(self):
        """As anotações da última vez fora do cabo, da saída até a volta (ou até agora)."""
        runs, run = [], []
        for e in (e for e in self.entries if e.time):
            if not e.flags & CABLE:
                run.append(e)            # a primeira é escrita logo que o cabo sai: é o ponto de partida
            elif run:
                runs.append(run)
                run = []
        if run:
            runs.append(run)
        long = [r for r in runs if r[-1].time - r[0].time >= 1800]
        return (long or runs or [[]])[-1]


def hours(seconds):
    return f"{int(seconds) // 3600}h{int(seconds) % 3600 // 60:02d}"


def summary(run):
    """A última vez fora do cabo, em palavras."""
    if len(run) < 2:
        return "Ainda não há uso fora do cabo para mostrar."
    first, last, inside = run[0], run[-1], run[1:]
    took, spent = last.time - first.time, first.percent - last.percent
    lit = sum(e.lit for e in inside)
    lines = [f"{hours(took)} fora do cabo: a bateria foi de {first.percent}% para {last.percent}%."]
    if spent >= 5 and took >= 1800:
        lines[0] += f" Nesse ritmo, uma carga dura cerca de {round(took / spent * 100 / 3600)} horas."
    lines.append(f"Tela acesa por {hours(lit)}, {sum(e.touches for e in inside)} toques, {sum(e.notices for e in inside)} avisos, "
                 f"{sum(e.raises for e in inside)} vezes ao levantar o pulso.")
    starts = [REASONS.get(e.reason, f"motivo {e.reason}") for e in inside if e.flags & STARTED]
    if starts:
        lines.append(f"Reiniciou {len(starts)} {'vez' if len(starts) == 1 else 'vezes'}: {', '.join(starts)}.")
    return "\n".join(lines)


def lit_by_hour(run):
    """[(início da hora, minutos de tela acesa)] para o gráfico."""
    total = {}
    for e in run[1:]:
        hour = e.time - e.time % 3600
        total[hour] = total.get(hour, 0) + e.lit / 60
    return sorted(total.items())
