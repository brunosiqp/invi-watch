# Passos e treino do app Saúde no relógio

O relógio não lê o app Saúde direto. Um atalho no iPhone lê os números e mostra uma notificação com o título
`Invi Saude`; o relógio a recebe pelo Bluetooth já pareado, guarda os números e não mostra nada na tela.
Não passa pela internet.

## O atalho (uma vez)

No app **Atalhos**, aba Atalhos, toque em **+** e dê o nome `Invi Saude`. Junte estas ações, nesta ordem:

1. **Buscar Amostras de Saúde**: Tipo `Passos`, Data de Início `é hoje`.
2. **Calcular Estatísticas**: `Soma` de `Amostras de Saúde`.
3. **Mostrar Notificação**: no texto, escreva `passos ` e escolha a variável `Estatísticas`. Abra a setinha da ação e
   ponha o título `Invi Saude`.

Toque em ▶ e permita que o Atalhos leia os Passos e mostre notificações. O número do relógio deve ficar igual ao do iPhone.

Os nomes das ações podem mudar um pouco conforme a versão do iOS.

## Para fazer sozinho

Aba **Automação**, **+**, **App**, escolha um app que você abre algumas vezes por dia, `Está Aberto`, e marque para
executar imediatamente, sem perguntar. Depois escolha o atalho `Invi Saude`.

Abrir um app garante que o iPhone está desbloqueado. Com ele bloqueado, há relatos de que o Atalhos não consegue ler o Saúde.

## Mais números (opcional)

Repita as ações 1 e 2 para cada um, antes da notificação, e junte ao texto. Vale qualquer ordem, e o que faltar é ignorado:

| No texto | Tipo no Saúde | Unidade |
|---|---|---|
| `passos` | Passos | |
| `km` | Distância a Pé + Corrida | km |
| `kcal` | Energia Ativa | kcal |
| `treino` | Minutos de Exercício | min |

Exemplo do texto pronto: `passos 6482 km 4,6 kcal 310 treino 35`

## Como o relógio usa

- O número do iPhone substitui o do relógio, que continua somando os próprios passos até o próximo aviso.
- À meia-noite tudo recomeça do zero.
- Para testar pelo cabo, sem o iPhone: comando `saude <texto em hexadecimal>` no console.
