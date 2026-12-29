# O relógio com um iPhone 16e

O relógio usa o iPhone de dois jeitos, e nenhum precisa de aplicativo:

- **Wi-Fi (Acesso Pessoal):** a internet do relógio, para falar com o gateway e se atualizar.
- **Bluetooth:** os avisos do iPhone no pulso. Não leva internet: o relógio só tem Bluetooth de baixo consumo,
  e o iPhone não compartilha a rede por ele.

```
relógio ──Wi-Fi 2,4 GHz──> iPhone (Acesso Pessoal) ──4G/5G──> Cloudflare ──> gateway ──> Invi
                                                   └────────> GitHub Releases (atualizações)
```

## Preparar o iPhone (uma vez)

1. **Ajustes > Acesso Pessoal**: ligue *Permitir Acesso a Outros*.
2. Ligue **Maximizar Compatibilidade**. Sem isso o iPhone pode usar só 5 GHz, que o relógio não enxerga.
3. Confira a senha do Wi-Fi nessa mesma tela.
4. Com essa tela **aberta**, rode no computador `python tools/setup_watch.py wifi` e escolha a rede. O nome
   vem do próprio relógio, então acentos e o apóstrofo de "iPhone de D’Ávila" não dão problema.

O relógio guarda até 3 redes (iPhone, casa, escritório) e entra na mais forte que encontrar.

## Parear o Bluetooth

1. Relógio no USB, `python tools/watch_app.py`, aba **iPhone**, *Parear iPhone*.
2. No iPhone: **Ajustes > Bluetooth** e toque em **Invi Watch**.
3. Em até 30 segundos, digite no iPhone o código de 6 números que aparece no relógio, e aceite receber as notificações.

Quem consegue conectar:

- Fora dos 2 minutos de pareamento, abertos só pelo cabo, o relógio não aparece para ninguém. Antes do primeiro
  pareamento o Bluetooth fica desligado.
- O código é sorteado a cada tentativa. Três erros fecham o pareamento.
- Depois de pareado, ele se anuncia sem nome, só para o iPhone dele reencontrar, e derruba quem não prova ser esse
  iPhone. Só um fica pareado: um novo substitui o anterior.

Se o Invi Watch não aparecer na lista, espere 30 segundos com a tela aberta: ele alterna dois formatos de anúncio.
Para trocar de iPhone, use *Esquecer iPhone* no programa e *Esquecer Este Dispositivo* no iPhone.

Os textos dos avisos vão do iPhone para a tela do relógio e não passam pelo gateway nem ficam gravados.

## No dia a dia

- O iPhone **para de anunciar o hotspot** depois de um tempo sem ninguém conectado, e o relógio não
  consegue religá-lo. Se aparecer SEM CONEXÃO: abra Ajustes > Acesso Pessoal, espere uns segundos e
  toque na tela do relógio.
- Conectado, o relógio fala com o gateway a cada 45 s, o que deve manter o hotspot ligado (a confirmar no aparelho).
- Se o sinal cair, ele reconecta sozinho, procurando cada vez mais espaçado (de 3 s até 1 min).
- Dados: uma pergunta falada usa menos de 1 MB; uma atualização, alguns MB.

## Caminho até o gateway

Fora do escritório o caminho é a Cloudflare ([CLOUDFLARE.md](CLOUDFLARE.md)): o relógio abre
`wss://seu-endereco/watch`, confere o certificado público e manda o token da pessoa. Na rede local ele
também aceita TLS direto com o certificado do gateway fixado ([INSTALL.md](INSTALL.md)).

## Ainda a medir no aparelho

Pareamento no iOS atual, alcance do hotspot, tempo de reconexão quando o iPhone dorme e o gasto de bateria dos dois.
