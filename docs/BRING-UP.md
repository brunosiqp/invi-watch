# Primeiro dia com o relógio

O firmware já está escrito, compila para a placa e foi testado no PC até onde dá sem o aparelho (veja
o fim da página). Aqui ficam só os passos que precisam do relógio, na ordem. Pare no primeiro que não passar.

## Preparar o computador (uma vez)

```powershell
pip install platformio
```

No Windows sem administrador, escolha uma pasta curta para o compilador. A padrão cria caminhos
maiores do que o Windows aceita e a instalação falha com `WindowsLongPathError`:

```powershell
[Environment]::SetEnvironmentVariable("PLATFORMIO_CORE_DIR", "C:\pio", "User")
```

Abra um terminal novo e compile. A primeira vez baixa cerca de 2 GB e, num notebook com antivírus, pode levar mais
de meia hora. Depois, mudar o código e compilar de novo leva poucos minutos.

```powershell
pio run -d firmware
```

## Pelo programa (o jeito mais simples)

Com o firmware compilado e o relógio no USB:

```powershell
python tools/watch_app.py
```

Na aba **Atualização**, *Instalar pela primeira vez* guarda uma cópia completa do que veio de fábrica e só então
grava. Depois, **Testes** cobre o passo 3, **Conexão** o passo 4 e **iPhone** o pareamento do Bluetooth. Em **Conexão**,
*Usar a rede deste computador* passa ao relógio o Wi-Fi em que o computador está, com a senha que o Windows já guarda
(ela não é mostrada). Para conhecer o programa sem o relógio, use `--demo`.
Os passos abaixo fazem o mesmo pela linha de comando.

## 1. Guardar o que veio de fábrica

Ligue o relógio no USB com um cabo **de dados**. Se ele não aparecer como porta COM, entre no modo de
gravação: segure BOOT, aperte e solte RST, solte BOOT.

```powershell
python -m esptool --chip esp32s3 read-flash 0 0x1000000 fabrica-t-watch-ultra.bin
```

*Passou:* arquivo de 16.777.216 bytes. Para voltar tudo como era: `python -m esptool --chip esp32s3 write-flash 0 fabrica-t-watch-ultra.bin`.

## 2. Gravar o firmware

```powershell
pio run -d firmware -t upload
```

*Passou:* a tela mostra INVI e depois "Este relógio ainda não foi configurado". Se a tela ficar preta,
aperte RST uma vez.

## 3. Testar as peças

```powershell
python tools/setup_watch.py test
```

Confere a assinatura das atualizações no próprio chip, toca um apito e grava 3 s do microfone num WAV.
Se o microfone sair baixo ou estourado: `python tools/setup_watch.py volume --mic 20` (padrão 18, de 0 a 40 dB).

*Passou:* as três linhas ok e dá para entender sua voz no WAV. O programa tem mais: cores da tela, toque e botões,
vibração, internet (diz se a rede troca os certificados) e memória.

## 4. Wi-Fi e gateway

No iPhone, prepare o hotspot como em [IPHONE.md](IPHONE.md) e deixe a tela Acesso Pessoal aberta.

```powershell
python tools/setup_watch.py wifi
```

```powershell
python tools/setup_watch.py gateway --url wss://relogio.seudominio.com/watch --tokens CAMINHO\tokens.json --person bruno
```

*Passou:* `python tools/setup_watch.py info` mostra `wifi=sim` e `conectado=sim`.

## 5. Primeira pergunta

Dois toques abrem o Invi, um toque começa a gravar (ele vibra), outro toque envia. *Passou:* o texto
aparece, a voz sai inteira e o 👍/👎 chega na fila de revisão.

## 6. Atualização pelo GitHub

Publique uma versão de teste ([UPDATES.md](UPDATES.md)) e rode `python tools/setup_watch.py update`.
*Passou:* o relógio pergunta, instala, reinicia e o `info` mostra a versão nova sem "(em teste)".

## 7. Medir

Tempo entre o fim da fala e o primeiro som; bateria em 1 h parado e em 1 h com 10 perguntas; alcance do
hotspot. Metas: menos de 6 s com cérebro rápido, um dia de trabalho por carga, voz de 10 s sem falhas.

## O que só o aparelho prova

Compilar não prova estes pontos. Se algo der errado, comece por aqui:

| Ponto | Onde ajustar |
|---|---|
| Tela volta a acender depois de dormir | `screenPower` em `firmware/src/main.cpp` |
| Toque alinhado com o desenho e com a tela apagada | `readTouch` em `main.cpp` |
| Volume da voz e ganho do microfone | `setup_watch.py volume` |
| Intensidade da vibração | `vibrate` em `main.cpp` |
| Hora certa depois de desligar | `clockFromRtc` em `main.cpp` |
| Consumo de bateria | `CLOCK_TO_SLEEP_MS` em `app.h`, brilho em `main.cpp` |
| Memória livre com a conexão segura e o Bluetooth juntos | `setup_watch.py info` (`memoria_minima`) |
| iPhone lista o relógio e aceita o código | `ADV_PAIRING` em `firmware/src/ble.cpp` |
