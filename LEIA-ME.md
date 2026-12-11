# Lance

Replay buffer leve no lugar do Alt+Z da NVIDIA. Fica na bandeja e guarda os últimos minutos da tela e do som do PC. O atalho salva o clipe.

## Uso
- Abra o `lance.exe`. Aparece um ícone vermelho perto do relógio (cinza = problema; passe o mouse em cima pra ver o motivo).
- **Alt+Z** salva o clipe. Toca um bipe quando termina (~0,1 s).
- O clipe vai para `Videos\Lance\<app em foco>\<App> 2026.12.06 - 21.30.12.mp4`. A pasta é criada se não existir.
  - Foco no jogo → pasta do jogo. Foco no desktop/Explorer → `Desktop`.
- **Clipes emendados:** o clipe pega os últimos N minutos *ou* só o que veio depois do clipe anterior (o que for menor). No ponto do corte eu forço um keyframe, então juntando os clipes no editor não sobra nem falta frame.
- Menu do ícone (botão direito): salvar agora, abrir pasta, mostrar último clipe, iniciar com o Windows, configuração.
- Duplo clique no ícone abre a pasta dos clipes.

## Configuração (`lance.ini`, ao lado do exe)
`atalho`, `minutos`, `fps`, `altura` (0 = monitor; 1080/720 deixam menor), `qualidade` (1–100), `teto_mbps`, `pasta`, `audio`, `som`, `monitor`, e a seção `[pastas]` (exe → nome da pasta).
Depois de editar: menu → *Recarregar configuração* (reinicia a captura, o buffer atual se perde).

## Como funciona (e por que não dá ban)
- **Captura:** Desktop Duplication do Windows, a mesma do "Captura de tela" do OBS e do compartilhamento do Discord. Pega o monitor inteiro: jogo, desktop, alt-tab. **Não injeta nada no jogo, não lê memória, não desenha overlay.**
- **Nome da pasta:** só pergunta ao Windows o caminho do .exe da janela em foco (a mesma consulta do Gerenciador de Tarefas).
- **Tudo na GPU:** tela → conversão NV12 por shader → NVENC (chip separado na placa). Os frames não passam pela CPU.
- **Buffer na RAM, já comprimido:** nada é gravado em disco até você clipar. Salvar = empacotar em MP4, sem comprimir de novo.
- **Som:** WASAPI loopback da saída padrão (troca sozinho se você mudar de fone pra caixa), AAC 192 kbps.
- **Tamanho:** qualidade constante, com teto automático de ~25 Mbps em 1080p60. O clipe do painel da NVIDIA tinha 50 Mbps fixos (500 MB em 81 s).

## Build e teste
```
build.bat
lance.exe --selftest C:\caminho\pasta
```
O selftest grava a tela real por ~13 s sem abrir janela e salva 3 clipes seguidos. Ele confere duração, emenda exata, keyframe no início, áudio, frames perdidos e CPU. O log fica em `selftest.log`.

Medido em 2026-12-06 (RTX 3090, 1080p60, com Minecraft rodando): 0 frames perdidos, CPU ~4% de um núcleo (0,15% do PC), conversão 0,007 ms/frame, 8–12 Mbps em jogo, atalho → clipe pronto em ~70–90 ms.
