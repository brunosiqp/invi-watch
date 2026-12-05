# O relógio com um iPhone 16e

Decisão em aberto: **como o relógio chega ao gateway quando está fora do escritório**. Nada disso foi
testado: o relógio ainda não chegou.

## O ponto de partida

O relógio é um cliente Wi-Fi (ESP32-S3). Ele **não** pareia com o iPhone como um Apple Watch. O iPhone
entra como uma **rede**: o relógio conecta no Wi-Fi do iPhone (Compartilhamento de Internet) e fala
com o gateway pela internet. Não precisa de aplicativo no iPhone.

```
relógio ──Wi-Fi──> Compartilhar Internet do iPhone ──4G/5G──> internet ──> gateway ──> Invi
```

## O que isso exige

1. **Ligar o Compartilhamento de Internet** no iPhone e ativar *Maximizar Compatibilidade*: o
   ESP32-S3 só usa Wi-Fi de 2,4 GHz e o iPhone, por padrão, pode oferecer só 5 GHz.
2. **O gateway precisa ser alcançável de fora.** Hoje ele escuta uma porta TCP com TLS na rede da
   Inventti. Opções:

| Opção | Como | Prós | Contras |
|---|---|---|---|
| A. VPN até o escritório | WireGuard no relógio | gateway continua interno | WireGuard no ESP32 é possível, mas é mais firmware para provar; mais bateria |
| B. Cloudflare (já aprovado) | gateway atrás de um Tunnel, relógio fala **WebSocket sobre HTTPS** (`wss`) levando os mesmos frames | sem porta aberta, certificado público, já aprovado | TCP puro **não** passa pelo Tunnel: precisa de um adaptador `wss` no gateway e no relógio (ainda não existe); o certificado fixado vira cadeia de CA pública |
| C. Gateway numa VM com IP público | mesmo TCP+TLS de hoje | nenhuma mudança de código | expõe uma porta na internet; o cérebro precisa ser alcançado de lá |

**Recomendação: B.** Usa o que já foi aprovado e não abre porta. O custo é um adaptador de transporte:
o formato dos frames não muda (`docs/PROTOCOL.md`), só o "cano" por onde passam. Nada disso é feito
antes de você decidir.

## Limites reais do iPhone

- O iOS desliga o Compartilhamento de Internet depois de um tempo sem aparelhos conectados e o
  relógio não consegue religá-lo. Na prática: **ligar o hotspot antes de usar** ou deixar a tela do
  iPhone acesa. Se isso incomodar, a saída é Wi-Fi de casa/escritório + hotspot como reserva.
- **Bluetooth direto** (relógio ↔ iPhone sem Wi-Fi) exigiria um **aplicativo iOS próprio**, com as
  limitações do iOS para apps em segundo plano e conta de desenvolvedor Apple. Fica como plano B.
- A bateria sofre mais no hotspot (iPhone e relógio). Medir no aparelho.

## Decisão: Cloudflare

Escolhida a opção B. O adaptador `wss` do gateway **está pronto e testado** (`watchgw/websocket.py`);
o passo a passo está em `docs/CLOUDFLARE.md`.

## O que falta

1. Cliente `wss` no relógio, com certificado por CA pública no lugar do fixado (só na bancada).
2. Limite de tentativas de token no gateway e, se quiser, Cloudflare Access, antes de expor.
3. `docs/INSTALL.md`: passo a passo de conectar o relógio no hotspot.
