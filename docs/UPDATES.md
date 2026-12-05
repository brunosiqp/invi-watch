# Atualizações do relógio (OTA)

Quando sai uma versão nova, o relógio avisa, a pessoa toca na tela, ele baixa, confere, instala e
reinicia sozinho. Ninguém pluga cabo.

```
release (tag vX.Y.Z)  →  GitHub Release  →  gateway (updates/)  →  relógio
 assina e empacota        guarda os 2 arquivos   só entrega arquivos    confere e instala
```

## Como a pessoa vê

1. O relógio conecta e diz sua versão no HELLO. Se o gateway tem uma versão **mais nova**, manda a oferta.
2. A tela mostra `ATUALIZAÇÃO vX.Y.Z · toque para instalar` (ver `design/watch-ui.html`, botão "Simular atualização").
3. Um toque: barra de progresso, `reiniciando…`, e o relógio volta já na versão nova.
4. Só se oferece com o relógio parado (Idle): nunca no meio de uma conversa. Fechar a oferta não instala nada.

## Por que não dá para empurrar código ruim

| Defesa | Onde |
|---|---|
| Nada instala sem o toque | `Session::acceptUpdate()` |
| Tamanho e SHA-256 conferidos enquanto baixa | `sha256.h`, no relógio |
| Assinatura ECDSA P-256 sobre `invi-watch-fw\n{versão}\n{tamanho}\n{sha256}` | o **relógio** confere, com a chave pública gravada no firmware |
| Gateway invadido ou arquivo trocado | não consegue assinar: o relógio recusa e avisa o gateway (`UPDATE_RESULT` 0) |
| Versão nova que não liga | volta para a anterior no próximo reinício (rollback do bootloader) |
| Canal | o mesmo TLS com certificado fixado e token por pessoa |

A chave **privada** só existe na máquina/segredo do CI que faz o release. Perdeu a chave = só
reinstalando por cabo. Guarde uma cópia em cofre.

## Fazer uma release

Uma vez:

```powershell
pip install "invi-watch[release]"
python tools/release.py keygen --out keys/
```

Ele imprime a chave pública como array C: coloque em `firmware/include/release_key.h` e grave o
relógio uma vez por cabo. Guarde `keys/release-key.pem` como segredo `INVI_WATCH_SIGNING_KEY` do
repositório e apague o arquivo local.

A cada versão:

```powershell
git tag v1.2.0; git push origin v1.2.0      # o workflow release.yml compila, assina e publica
```

Ou à mão: `python tools/release.py pack firmware.bin --version 1.2.0 --key keys/release-key.pem --notes "Novo visual" --github`

## Levar a release ao gateway

```powershell
python tools/fetch_release.py OWNER/REPO --dest updates/    # GITHUB_TOKEN se o repositório for privado
```

Rode à mão ou num agendador (a cada 10 min). O gateway percebe o `manifest.json` novo sozinho, sem
reiniciar. Se o arquivo não bater com o manifesto (tamanho/SHA-256), ele **não oferece**.

## Protocolo

`UPDATE_OFFER 10` (gateway→relógio) · `UPDATE_ACCEPT 11` · `UPDATE_CHUNK 12` (≤ 8192 B) ·
`UPDATE_END 13` (assinatura) · `UPDATE_RESULT 14`. Detalhes em `docs/PROTOCOL.md`.

## O que está verificado e o que não está

- **Verificado por testes** (Python + C++ no CI): oferta só para versão mais nova, relógio antigo sem
  versão continua funcionando, download em pedaços, SHA-256, rejeição de imagem adulterada, maior ou
  menor que o anunciado, assinatura recusada, falha de gravação, silêncio do gateway, assinatura
  gerada em Python e conferida com a mesma mensagem que o relógio monta.
- **Só se prova no aparelho** (`firmware/src/main.cpp`, tudo `TODO`): gravar na partição OTA,
  conferir a assinatura com o mbedtls, reiniciar e o rollback automático. Enquanto
  `verifySignature` não existir ela devolve `false`, ou seja, **atualizar fica impossível, não
  inseguro**.
- A partição precisa de duas áreas de app (OTA) e `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`. O relógio
  tem 16 MB de flash, folga de sobra, mas a tabela de partições é decidida na bancada.
