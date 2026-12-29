# O relógio com um iPhone 16e

O relógio não pareia com o iPhone como um Apple Watch: ele usa o iPhone como **rede**. Conecta no
Acesso Pessoal (hotspot) e fala com o gateway pela internet. Não precisa de aplicativo.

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

Alcance do hotspot, tempo de reconexão quando o iPhone dorme e o gasto de bateria dos dois.
