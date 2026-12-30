# Gateway pela Cloudflare (relógio fora do escritório)

O relógio, no hotspot do iPhone, chega ao gateway por `wss://` (WebSocket sobre HTTPS). A
Cloudflare termina o TLS com certificado público e o **Tunnel** entrega ao gateway, que continua
dentro da rede, sem porta aberta no roteador.

```
relógio ──wss──> Cloudflare ──> cloudflared (no PC do gateway) ──> ws://127.0.0.1:8444/watch ──> gateway
```

Os frames são exatamente os de `docs/PROTOCOL.md`; só o "cano" muda (`watchgw/websocket.py`, sem
dependências). A autenticação continua sendo o token da pessoa no `HELLO`, dentro do fluxo.

## Custo

O Cloudflare Tunnel está no plano gratuito, pelo que sei hoje (confira em cloudflare.com antes de
contar com isso). Você só precisa de um domínio na Cloudflare: se a Inventti já tem um, um
subdomínio (`relogio.suaempresa.com.br`) resolve.

## Passo a passo

1. **Gateway com WebSocket** (porta só em localhost; o TLS é da Cloudflare):
   ```powershell
   python -m invi_watch.servir --voz voz.onnx --ws-porta 8444
   ```
   O servidor recusa `--ws-host` fora de localhost. Teste: `curl http://127.0.0.1:8444/health` responde `ok`.
2. **Instalar o `cloudflared`** no mesmo PC e criar o túnel (painel Zero Trust → Networks → Tunnels,
   ou `cloudflared tunnel login` e `cloudflared tunnel create invi-relogio`).
3. **Rota**: hostname `relogio.suaempresa.com.br` → serviço `http://127.0.0.1:8444`. WebSocket
   funciona sem configuração extra.
4. **Rodar como serviço** (`cloudflared service install`), para subir com o PC.
5. **Testar de fora** (4G, fora da rede da empresa), com o simulador:
   ```python
   SimulatedWatch("relogio.suaempresa.com.br", 443, "w1", TOKEN,
                  ssl_context=ssl.create_default_context(), ws_path="/watch")
   ```
6. **No relógio**, pelo cabo USB:
   ```powershell
   python tools/setup_watch.py gateway --url wss://relogio.suaempresa.com.br/watch --tokens CAMINHO\tokens.json --person bruno
   ```
   O certificado é conferido pela cadeia pública.

## Só para experimentar, sem conta nem domínio

`cloudflared tunnel --url http://127.0.0.1:8444` cria um endereço `https://algo.trycloudflare.com` na hora. Ele
muda toda vez (e aí é preciso regravar o endereço no relógio), não tem garantia de funcionamento e fica aberto na
internet enquanto roda. Serve para a bancada, não para o dia a dia.

## Segurança: o que muda

| | TCP + TLS (rede da empresa) | wss pela Cloudflare |
|---|---|---|
| TLS | certificado fixado (pinning) | CA pública; a Cloudflare vê o tráfego decifrado |
| Porta aberta no roteador | sim | não |
| Quem alcança o gateway | quem está na rede | qualquer um pela internet; **só o token barra** |

- A Cloudflare **vê o áudio e o texto** em claro (ela termina o TLS). Se isso não for aceitável
  para algum conteúdo, a saída é VPN (`docs/IPHONE.md`). Decida com a governança de IA.
- **Limite de tentativas** (`watchgw/throttle.py`, ligado por padrão): 5 falhas de login em 60 s e
  aquele endereço fica bloqueado por 5 min, mesmo com o token certo. Conta token errado, conexão
  que nunca manda `HELLO` e lixo no lugar do `HELLO`. Atrás da Cloudflare o endereço real vem do
  cabeçalho `CF-Connecting-IP`, **só aceito quando a conexão vem do próprio computador** (o
  `cloudflared`); ninguém na rede consegue se passar por outro endereço. O registro fica em memória:
  reiniciar o gateway zera. Limite: duas pessoas atrás do mesmo IP (mesma rede 4G compartilhada)
  dividem a contagem.
- Como o endereço é público, **proteja o token** e considere o **Cloudflare Access com service
  token** à frente do `/watch` e as regras de limite de requisições da própria Cloudflare.
- `/health` responde `ok` sem autenticação e não expõe mais nada.
- Mantenha `--ws-host 127.0.0.1`: aberto na rede, o WebSocket passaria sem TLS.

## Verificado e não verificado

- **Verificado por testes**: handshake (com o exemplo da RFC 6455), pergunta e resposta, token
  errado, aviso empurrado, download de atualização, mensagens fragmentadas, ping/pong, e a recusa
  de quadros sem máscara, de texto e gigantes.
- **Verificado com o código do relógio** (`tools/run_e2e_tests.py`): o mesmo cliente WebSocket do firmware contra
  este gateway, com pergunta, joinha, aviso e atualização assinada.
- **Não verificado**: a passagem real pela Cloudflare (nenhum túnel foi criado ainda) e o limite de
  ociosidade do proxy (o gateway manda ping a cada 25 s e o relógio a cada 45 s por precaução).
