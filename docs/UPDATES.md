# Atualizações do relógio

Você lança uma versão no GitHub Releases, o relógio percebe sozinho, pergunta na tela e, com um toque em
**Instalar**, baixa, confere, instala e reinicia. Sem cabo e sem depender do gateway.

```
git tag v0.2.0  →  GitHub Actions  →  GitHub Release  →  relógio (Wi-Fi do iPhone)
                   testa, compila,     firmware +         pergunta, confere,
                   assina, publica     manifest.json      instala, reinicia
```

## Como a pessoa vê

1. O relógio consulta a última release quando liga e conecta no Wi-Fi, e depois a cada 6 horas.
2. Se a versão é **mais nova** e ninguém está conversando, ele vibra e mostra a versão, o que mudou e
   dois botões: **Depois** e **Instalar**.
3. **Depois**, ou 30 segundos sem tocar: nada é instalado e ele pergunta de novo em 24 horas.
4. **Instalar**: barra de progresso, conferência da assinatura e reinício já na versão nova.

Se a internet cair no meio, nada muda: a versão atual continua e ele tenta de novo em 30 minutos.

## Lançar uma versão

1. Mude o número em `firmware/VERSION` (ex.: `0.2.0`) e faça o commit.
2. Crie a tag com uma ou duas frases curtas: **elas aparecem no relógio** (até 160 caracteres).
3. Envie a tag. O resto é automático (`.github/workflows/release.yml`).

```powershell
git tag -a v0.2.0 -m "Voz mais alta e bateria durando mais"
```

```powershell
git push origin v0.2.0
```

Não marque a release como *pre-release* no GitHub, nem para uma beta: o relógio procura a "latest", e o GitHub
não considera pre-releases nela. Para testar a pergunta no relógio, a versão publicada precisa ser maior que a dele.

A release não sai se a tag for diferente de `firmware/VERSION`, se algum teste falhar, se não compilar ou
se a chave não for a que os relógios conhecem.

## A chave de assinatura (uma vez)

```powershell
python tools/release.py keygen --out keys
```

- A parte **pública** vai em `firmware/include/release_key.h` e fica gravada no relógio.
- A parte **privada** (`keys/release-key.pem`, ignorada pelo git) vira o segredo do repositório:

```powershell
Get-Content -Raw keys\release-key.pem | gh secret set INVI_WATCH_SIGNING_KEY -R brunosiqp/invi-watch
```

Guarde uma cópia num cofre de senhas e apague o arquivo. **Sem a chave, só dá para atualizar por cabo**;
com ela na mão de outra pessoa, essa pessoa consegue fazer firmware que o relógio aceita.

## Por que não entra código ruim

| Defesa | Onde |
|---|---|
| Nada instala sem o toque em Instalar | `app.h`, `net.cpp` |
| Só versão mais nova; nunca volta para uma antiga | `isNewer`, `update.h` |
| Tamanho e SHA-256 conferidos enquanto baixa | `Updater`, `update.h` |
| Assinatura ECDSA P-256 sobre versão, tamanho e SHA-256 | `release_verify.h`, com a chave gravada no relógio |
| GitHub ou gateway invadido | não tem a chave privada: o relógio recusa |
| Duas áreas de firmware | a que está rodando nunca é apagada (`firmware/partitions.csv`) |
| Versão nova que não funciona | só é confirmada depois de conectar de verdade; se não conseguir, o próximo reinício volta para a anterior |
| Segredos | nenhum no firmware: Wi-Fi e token ficam só na memória do relógio e sobrevivem às atualizações |

## Pelo cabo

`python tools/watch_app.py`, aba **Atualização**: procura a última versão no GitHub, confere tamanho, SHA-256 e
assinatura com a mesma chave gravada no relógio e grava. Wi-Fi e token continuam no relógio.

## Pelo gateway (opcional)

Numa rede sem acesso ao GitHub, o gateway também pode oferecer a versão:

```powershell
python tools/fetch_release.py brunosiqp/invi-watch --dest updates
```

As mesmas conferências valem. Redes que inspecionam HTTPS (comum em empresas) trocam o certificado do
GitHub e o relógio recusa a conexão: nelas, use o hotspot ou este caminho.

## O que está verificado

- **No PC, com o código do relógio:** oferta, download em pedaços, manifesto truncado ou adulterado,
  arquivo maior, menor ou trocado, assinatura de outra chave, versão alterada depois de assinada, queda no
  meio, e a instalação completa de uma versão assinada servida pelo gateway real (`tools/run_e2e_tests.py`).
- **Só no aparelho:** gravar na segunda área, reiniciar nela e a volta automática ([BRING-UP.md](BRING-UP.md), passo 6).
