# BDSM Link - plugin nativo (dock) para OBS Studio

Extensão de verdade para o **OBS Studio 32.x**: um plugin C++17/Qt6 que adiciona o
**dock "BDSM Link"** (acoplável, em *Exibir > Painéis (Docks)*) e mostra, para cada celular BDSM
(Braga Digital Studio Mobile) da rede:

- nome do aparelho, estado da conexão e o endereço `IP:porta`;
- **bateria** (com alerta vermelho abaixo de 20%), **lente**, **fonte** de captura, **FPS** e **REC**;
- o nome da **fonte NDI** (`BDSM (<nome>)`) e o **seletor/mapeamento da fonte NDI do OBS** por
  dispositivo (fontes do DistroAV: tipo `ndi_source`, chave `ndi_source_name`);
- o **retorno de tally** em tempo real: borda e selo **vermelho = NO AR (Programa)**,
  **verde = PRÉVIA (Preview)**, cinza = **FORA** (sempre com cor E texto). O plugin também **envia** o `TALLY_UPDATE` ao celular
  (só quando muda), considerando cenas aninhadas, grupos, itens ocultos e o Modo Estúdio;
- botões **Parear / Esquecer / Remover** por celular e **Procurar na rede (mDNS)**;
- **integração com o DistroAV** (plugin NDI do OBS): indicador "DistroAV instalado?" e o botão secundário
  **"+ NDI"**, que cria (ou reutiliza, sem duplicar) a fonte NDI do celular e já vincula o tally;
- indicador global **"x celulares NO AR"** no topo do dock;
- **fonte `BDSM (BSP)`** (nova): recebe **vídeo H.265 (HEVC) ou H.264 + áudio AAC** do celular pelo protocolo próprio **BSP v2** (descoberta mDNS, controle TCP, mídia RTP/UDP cifrada com AES-128-GCM), decodifica com o FFmpeg que o próprio OBS já traz e entrega ao OBS como fonte assíncrona de vídeo e áudio. **Não precisa de DistroAV nem de NDI.** O dock cria a fonte com o botão principal **"Adicionar ao OBS"**, o tally acompanha a fonte BSP sozinho, e o dock mostra o estado do BSP por celular (Desligado / Aguardando / Recebendo, RTT, perda, bitrate). Veja a seção "Fonte BSP" abaixo.

O pareamento usa o protocolo de consentimento duplo do app (código de 4 dígitos nos dois lados,
aprovação no celular). Detalhes do protocolo: [`../.docs/BDSM_PLUGIN_OBS.md`](../.docs/BDSM_PLUGIN_OBS.md) seções 5 e 6.
Esta pasta **não altera** o script Python em [`../obs-plugin/`](../obs-plugin/), que continua funcionando.

---

## ATENÇÃO: o código ainda NÃO foi compilado

Esta rodada deixou o projeto **pronto para compilar no CI do GitHub Actions**. O PC de desenvolvimento
não tem MSVC/Qt e nada foi instalado. O que foi (e o que não foi) verificado:

| Parte | Situação |
| :-- | :-- |
| **Lógica pura** (`core/`: JSON, LinkState, tally, WebSocket RFC 6455, SHA-1/base64, pareamento, mDNS, backoff, armazenamento/DPAPI) | **Compilada e testada localmente** com g++ (MSYS2/UCRT64, `-Wall -Wextra -Wpedantic`, sem avisos): **197 testes passaram** com g++ e com MSVC 19.44 (79 anteriores + 104 do BSP: JSON de controle, HMAC/HKDF/AES-GCM com vetores oficiais, RTP, H.264/HEVC/AAC/Opus, reordenação, jitter buffer, sincronismo A/V, máquina de estados, retorno binário, NACK por prazo, FEC XOR, tendência do atraso, fuzz e capturas reais do simulador; + 14 da Fase 3: tally automático das fontes BSP, `bspStreamName` do LinkState e nomes de fonte neutros), inclusive DPAPI e CNG (`bcrypt`) reais do Windows. Além disso, `tools/run-bsp-e2e.sh` roda o `core/` contra o simulador da fonte em loopback (controle TCP + RTP/UDP + AEAD + perda/reordenação/duplicatas, com e sem NACK/FEC): **7 cenários OK**. |
| Chamadas à API do OBS (`obs_scene_graph.cpp`, `obs_ndi_integration.cpp` [criar/reutilizar fonte `ndi_source`, detectar o DistroAV, transição], registro do módulo e do dock, callbacks do frontend) | **Só verificadas por sintaxe** (`g++ -fsyntax-only -Wall -Wextra`, sem avisos) contra os headers oficiais do OBS **32.2.2** baixados do GitHub (`libobs` + `frontend/api`, com um `obsconfig.h` de mentira). Não foram linkadas nem executadas. |
| Camada Qt (`link_connection`, `device_manager`, `bdsm_dock`, `mdns_discovery`, `tally_controller`, `plugin-main`) | **Nunca compilada** (não há Qt no PC). Revisão estática manual apenas. |
| **Camada Qt/OBS/FFmpeg do BSP** (`src/bsp_*.cpp`, `obs_bsp_integration.cpp`, mudanças no dock/`plugin-main`/`device_manager`) | **Nunca compilada nem linkada nem executada.** Verificada por sintaxe com `g++ -fsyntax-only -Wall -Wextra -Wpedantic` contra os headers **reais** do OBS 32.2.2, do **FFmpeg n8.1.2** (obs-deps 2026-07-15) e do **Qt 6.11.1** (obs-deps-qt6): **sem erros e sem avisos** (`tools/syntax-check.sh`). Isso não substitui o MSVC: ver "Riscos do BSP". As mudanças da Fase 3 em `bdsm_dock`, `device_manager` e `obs_scene_graph` (tally automático do BSP, botão principal do BSP) **não** passaram por essa verificação (sem o cache de headers na máquina): só revisão manual; o primeiro compilador delas é o CI. |
| CMake/presets do template com OBS 32.2.2, workflow, **instalador Inno Setup (incluindo a página de pré-requisitos em Pascal Script)** | **Nunca executados** (nem o Inno Setup existe neste PC). |
| Integração com o DistroAV real (`ndi_source`/`ndi_source_name`) | **Conferida no código-fonte do DistroAV 6.2.1** (leitura), **não testada** com o DistroAV instalado. |
| Teste no OBS real, com celular real | **Pendente** (ver o checklist no final). |

Espere **erros de compilação/link no primeiro run do CI** (ver "Pontos de maior risco" abaixo).

---

## Requisitos

- **OBS Studio 32.2 ou mais novo** (Windows x64, Qt6; testado também no 33.0.3). Alvo de compilação: 32.2.2.
- Celular com o app BDSM com o **LinkServer ligado** (padrão), na mesma rede (porta 8080), e o **BSP ligado** no app.
- **Não** use ao mesmo tempo o script Python `bdsm_link_obs.py` (ver "Migrar do script Python").
- **Só para o caminho NDI (opcional, botão "+ NDI"):** **DistroAV** (ex-obs-ndi; versão consultada: **6.2.1**, 24/04/2026)
  instalado **e carregado**, e o **NDI Runtime** 6.3 ou superior (<https://ndi.video/tools/>). O BDSM Link **não** inclui nem
  redistribui o DistroAV nem o NDI (licenças). Releases: <https://github.com/DistroAV/DistroAV/releases/latest> · guia:
  <https://github.com/DistroAV/DistroAV/wiki/1.-Installation> (ou `winget install --exact --id DistroAV.DistroAV`).

No caminho NDI, o BDSM Link só faz **telemetria, tally e a criação da fonte**: o vídeo/áudio NDI é recebido pelo DistroAV.

**Fonte BSP (alternativa ao NDI):** não exige DistroAV nem NDI Runtime. Exige o app BDSM com o módulo BSP ligado, o celular **pareado no dock** (o BSP reaproveita o token), a mesma rede (mDNS e UDP liberados) e um OBS 32.x cujo `bin\64bit` tenha o FFmpeg 8.1 (`avcodec-62.dll`; é o caso do OBS 32.2.x).

## Versões escolhidas (consultadas em 04/10/2026) e por quê

| Item | Versão | Motivo |
| :-- | :-- | :-- |
| OBS Studio (headers/libobs/obs-frontend-api) | **32.2.2** (última estável, 14/08/2026) | É a série do usuário (32.x). A 33.0.0 ainda está em beta. |
| obs-deps (pré-compilado) e Qt6 | **2026-07-15** (Qt **6.11.1**) | São exatamente as versões fixadas no `CMakePresets.json` do OBS 32.2.2; compilar contra o mesmo Qt do OBS evita incompatibilidade de ABI. Hashes SHA-256 copiados de lá. |
| `obs-plugintemplate` | `master` (último commit 09/12/2025) | Estrutura CMake/presets/`buildspec.json`/`cmake/`/scripts do template oficial. O `buildspec.json` do template ainda aponta para o OBS 31.1.1; aqui foi atualizado para 32.2.2 (o hash do `.zip` do código-fonte foi calculado localmente). |
| CMake / compilador | CMake 3.28+, Visual Studio 2022 (runner `windows-2022`; o `windows-latest` agora traz só o VS 2026), **C++17** | Exigências do template/OBS (SDK do Windows 10.0.20348+). |
| DistroAV (só referência, não embutido) | **6.2.1** (24/04/2026; `README` lista NDI Runtime 6.3+) | Código-fonte lido na tag `6.2.1` (`src/ndi-source.cpp`, `src/plugin-main.cpp`, `src/ndi-finder.cpp`): fonte de entrada de id **`ndi_source`**; configuração **`ndi_source_name`** (string, nome NDI completo `MAQUINA (nome)`; outras chaves: `ndi_bw_mode`, `ndi_sync`, `latency`, `ndi_behavior`, `ndi_audio`...); o `NDIFinder` lista as fontes com `show_local_sources = true` (por isso aparecem `LOCALHOST (...)`); o DistroAV lê o NDI Runtime pela variável **`NDI_RUNTIME_DIR_V6`** (macro `NDILIB_REDIST_FOLDER` do SDK) e, se não carregar a biblioteca, o módulo não carrega. |
| Plataformas | **Somente Windows x64** | macOS/Linux exigem hashes/dependências que não foram preparados; o template os suporta, mas ficaram fora (ver "macOS e Linux"). |

**Descoberta importante:** o Qt6 pré-compilado do OBS (obs-deps) contém só `qtbase`, `qtsvg`,
`qtimageformats`, `qtmultimedia`, `qtshadertools` e `qttools`. **Não existe o módulo Qt WebSockets**
(`QWebSocket`). Por isso o WebSocket (RFC 6455) foi implementado em `core/ws_codec.*` (puro, testado)
sobre `QTcpSocket` (Qt Network, que faz parte do `qtbase`). O pareamento HTTP usa `QNetworkAccessManager`.

## Como o CI compila

Workflow: [`.github/workflows/build.yml`](.github/workflows/build.yml)
(precisa estar na raiz do repositório para o GitHub executá-lo).

Dispara em: push em `main`/`master` e PRs que mexam em `**`, tags `v*` e
execução manual. Jobs:

1. **core-tests** (Ubuntu): preset `tests-only` (sem OBS/Qt) + `ctest`. Rápido; falha cedo se a lógica quebrar.
2. **windows-x64** (`windows-2022`, MSVC): usa os scripts do template
   (`.github/scripts/Build-Windows.ps1`: preset `windows-ci-x64`, baixa e valida por SHA-256 o código do OBS 32.2.2,
   obs-deps e Qt6, compila libobs/obs-frontend-api e o plugin), roda o **CTest**, empacota o **ZIP**
   (`Package-Windows.ps1`) e gera o **instalador** com **Inno Setup**
   (`installer/bdsm-link.iss`). Publica artefatos em todo push/PR: ZIP, `*-setup.exe` e PDBs.
3. **release** (só em tag `v*`): cria a Release do GitHub com o ZIP e o instalador. A versão do
   plugin vem da tag (`v1.2.3` vira `1.2.3`).

O passo **"Diagnostico - dependencias da DLL (dumpbin)"** (não falha o build) lista de quais DLLs o plugin depende; esperado: `obs.dll`, Qt6, `bcrypt.dll` e, em *delay load*, `avcodec-62.dll`, `avutil-60.dll`, `swscale-9.dll`. O CMake imprime `BSP: FFmpeg encontrado` (ou um `WARNING`) ao configurar.

Observação: o preset de CI do template liga `CMAKE_COMPILE_WARNING_AS_ERROR`; aqui ele fica **desligado**
(`windows-ci-x64` em `CMakePresets.json`) até o primeiro build limpo. Depois do primeiro verde, volte para `true`.

## Instalar (usuário final)

Layout recomendado pela [documentação do OBS](https://obsproject.com/kb/plugins-guide) (o nome da DLL = nome da pasta):

```
C:\ProgramData\obs-studio\plugins\bdsm-link\bin\64bit\bdsm-link.dll
C:\ProgramData\obs-studio\plugins\bdsm-link\data\locale\en-US.ini  (e pt-BR.ini)
```

O local antigo (`C:\Program Files\obs-studio\obs-plugins\64bit`) está **obsoleto** e não é usado.

### Com o instalador (recomendado)

1. Baixe `bdsm-link-<versão>-windows-x64-setup.exe` na página de *Releases* (ou nos artefatos do run do CI).
2. Execute o instalador. Ele pede administrador e instala sempre em `%PROGRAMDATA%\obs-studio\plugins\bdsm-link\`
   (todos os usuários; a opção por usuário foi removida porque o OBS 32 **não carregou** o plugin a partir de
   `%APPDATA%\obs-studio\plugins` em teste real). Ele faz o resto sozinho:
   - se o **OBS estiver aberto**, pede para você fechá-lo (**Repetir** / **Cancelar**) antes de copiar a DLL; nunca fecha o
     OBS por conta própria. O desinstalador faz o mesmo;
   - se uma versão antiga instalou em `%APPDATA%\obs-studio\plugins\bdsm-link`, **apaga essa pasta** e a entrada antiga em
     *Configurações > Aplicativos*, para só a cópia do `ProgramData` existir.
3. A página **Pré-requisitos** (só aparece se algo faltar ou o OBS estiver aberto) avisa se o **OBS Studio** não foi encontrado
   ou se não tem o FFmpeg que a fonte BSP usa (`avcodec-62.dll`, OBS 32.2 ou mais novo). É **só um aviso: você pode
   continuar**. Para a fonte BSP não é preciso instalar mais nada.
4. Abra o OBS. O dock aparece em **Exibir > Painéis (Docks) > BDSM Link** (ligue-o se estiver oculto) e pode ser
   arrastado/acoplado onde quiser.

Desinstalar: *Configurações > Aplicativos > BDSM Link para OBS Studio* (o desinstalador é registrado pelo instalador).
O token pareado fica em `%APPDATA%\obs-studio\plugin_config\bdsm-link\bdsm_link.json` e **não** é apagado; remova a pasta
para esquecer tudo.

### Manualmente (ZIP)

1. Baixe `bdsm-link-<versão>-windows-x64.zip`. Ele contém a pasta `bdsm-link\` já no layout acima (sem `.pdb`).
2. Com o OBS **fechado**, extraia a pasta `bdsm-link` dentro de `C:\ProgramData\obs-studio\plugins\` (todos os usuários,
   precisa de administrador; **não** use `%APPDATA%\obs-studio\plugins\`, que não carregou no teste real). Resultado esperado:
   `...\plugins\bdsm-link\bin\64bit\bdsm-link.dll` e `...\plugins\bdsm-link\data\locale\*.ini`.
   (`ProgramData` é uma pasta oculta: digite o caminho na barra do Explorer.)
3. Apague a cópia antiga em `%APPDATA%\obs-studio\plugins\bdsm-link`, se existir, e abra o OBS. (DistroAV e NDI Runtime só
   para o caminho NDI opcional; links em "Requisitos".)

Formato legado (não recomendado): a DLL em `Program Files\obs-studio\obs-plugins\64bit` e a pasta `data` em
`...\obs-studio\data\obs-plugins\bdsm-link` também funciona se copiado à mão.

## Usar o dock

1. No celular, abra o app BDSM (LinkServer ligado e o **BSP** ou o **NDI** ligado). No dock, digite o **IP** (ex.: `192.168.0.20` ou
   `192.168.0.20:8080`) e clique **Adicionar**, ou clique **Procurar na rede (mDNS)**.
2. Clique **Parear**. O dock mostra um **código de 4 dígitos** e o celular mostra um diálogo com o mesmo código:
   **confira que são iguais** e aprove no celular (o pedido expira em 90 s).
3. Conectado: o cartão mostra bateria, lente, fonte, FPS, REC e o nome do NDI, atualizados a ~2 Hz.
4. **Adicionar a fonte no OBS.** A ação principal do cartão, **"Adicionar ao OBS"**, cria a fonte **BSP** (sem NDI nem
   DistroAV; ver "Fonte BSP" abaixo). O cartão fica **Disponível** (verde) com o BSP **ou** o NDI ligado no celular; com os
   dois desligados mostra "NDI desligado". O botão secundário **"+ NDI"**:
   - **cria** a fonte "NDI Source" do DistroAV chamada `BDSM - <aparelho>` com o nome NDI `BDSM (<nome do NDI>)`
     (o que o celular anuncia) e a coloca na **cena atual** (no **Modo Estúdio**, na cena em **preview**, que é a que
     você está editando). Se o nome já estiver em uso, vira `BDSM - <aparelho> (2)`;
   - se a fonte **já existe** em alguma cena (casando pelo nome NDI, sem diferenciar maiúsculas/espaços e ignorando o
     prefixo da máquina, p. ex. `LOCALHOST (...)`), o cartão **mostra em quais cenas ela está** e o botão só a
     **reutiliza** (a mesma fonte entra na cena atual; nada é duplicado). Se já está na cena atual, o botão fica
     desabilitado;
   - **registra sozinho o mapeamento** celular → fonte do OBS (o mesmo do seletor "Fonte NDI do OBS") para o tally;
   - se o DistroAV **não** estiver carregado, só o **"+ NDI"** fica **desabilitado** (a explicação está na dica do botão) e
     o menu ⋮ mostra **"Como instalar o DistroAV"** (abre a página de instalação no navegador). O BSP não é afetado.
   O tamanho/posição da fonte na cena é o padrão do OBS (ajuste como qualquer fonte).
5. **Tally** (retorno ao celular, **só quando muda** e **reenviado ao reconectar**). Por celular o dock mostra **cor e
   texto**: vermelho **NO AR**, verde **PRÉVIA**, cinza **FORA**; no topo, **"x celulares NO AR"**. O plugin descobre qual
   fonte do OBS é o celular casando a fonte **BSP** (ver "Fonte BSP > Como usar", item 4) ou a fonte NDI do DistroAV
   (`ndi_source_name`, ex.: `BDSM (Galaxy S20 FE)`) com o `ndiStreamName` que o celular publica; se não casar, escolha a
   fonte no menu ⋮ > **Fonte do OBS para o tally** (mapeamento manual salvo por celular, tem prioridade). Regras:
   - **PROGRAM > PREVIEW > OFF.** Uma cena "conta" se a fonte estiver **visível**, mesmo dentro de **cena aninhada** ou
     **grupo**; item **oculto** não conta. **PREVIEW só existe no Modo Estúdio** (a cena em preview).
   - **Transição em andamento** (Fade, Stinger etc.): quem está na cena de **origem** continua **NO AR** até a transição
     terminar; quem está só na cena de **destino** fica em **PRÉVIA** e vira **NO AR** quando ela termina (o OBS já chama o
     destino de "programa" no início; o plugin reavalia a cada ~120 ms durante a transição e no evento de fim). Sem
     informação confiável da origem (p. ex. vindo do preto), vale a regra normal.
   - Ao fechar o OBS ou **Remover** o celular, o plugin envia `OFF` antes de desconectar (a borda do celular apaga).
6. **Esquecer** apaga o token (volta a "Não pareado"); **Remover** tira o celular da lista (e o token). Se o operador
   **revogar** o acesso no celular, o plugin apaga o token e pede novo pareamento automaticamente.
7. **Bateria < 20%:** o valor fica vermelho com "BATERIA BAIXA", aparece um aviso no topo do dock e uma linha no log do OBS.

O token **nunca** é exibido nem escrito em log. No Windows ele é guardado com **DPAPI** (escopo do usuário).

**Formato do tally (conferido no app Android, `core-network/.../LinkModule.kt`):** o plugin envia
`{"type":"TALLY_UPDATE","state":"PROGRAM|PREVIEW|OFF"}` (~45 caracteres); o servidor ignora mensagens com mais de
**1.024 caracteres** ou de outro tipo, e fecha a conexão com quadros WebSocket acima de **8 KB**.

## Fonte BSP: vídeo e áudio direto do celular, sem NDI (Fase 1, lado do receptor)

O plugin registra a **fonte `BDSM (BSP)`** (id `bdsm_bsp_source`; flags `OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE`).
Ela implementa o **receptor** do **BSP v2 (Braga Stream Protocol)**, cuja especificação normativa é `.docs/BSP_ESPECIFICACAO.md` do repositório do app:

| Plano | Como o plugin faz |
| :-- | :-- |
| Descoberta | mDNS `_bsp._tcp` (`BspBrowser`: consulta com *unicast-response* + escuta do grupo 224.0.0.251:5353) ou `IP[:porta]` manual (porta padrão 7070). |
| Controle | `QTcpSocket` (thread da UI, como o `link_connection`): HELLO com prova `HMAC-SHA256(Kt, nonceR \|\| "BSP-HELLO")`, `Kt = SHA-256(token)`; WELCOME; READY; HEARTBEAT 1/s (RTT); SR; META; STOP/START; FORMAT; BYE. Linhas JSON de até 8 KiB, todos os campos com limites. |
| Mídia | `QUdpSocket` numa **thread própria** (`BspMediaWorker`, com `waitForReadyRead`, nunca bloqueia a UI): AES-128-GCM por pacote (AAD = cabeçalho RTP, janela anti-repetição de 1024), reordenação (janela de 64; 512 com NACK), FEC XOR (PT 98, SSRC próprio: reconstrói 1 perda por grupo de até 10 pacotes), desempacotadores RFC 6184 (NAL única, STAP-A, FU-A), RFC 7798 (HEVC), RFC 3640 (AAC-hbr) e RFC 7587 (Opus), jitter buffer adaptativo e relógio comum A/V pelo SR. |
| Retorno | NACK por prazo (só pede o que ainda chega a tempo: tempo restante > RTT/2 + 5 ms; até 2 pedidos por pacote, espaçados de RTT + 10 ms; teto de 200 pacotes/s), PLI quando um quadro não pôde ser reconstruído (no máximo 1 por 500 ms, e só se o próximo IDR agendado está a mais de 300 ms) e REPORT a cada 250 ms (perda antes da recuperação, jitter, tendência do atraso `delayGradUs`, buffer, kbps), por UDP para a `feedbackPort` do WELCOME. |
| Saída | `obs_source_output_video2` (I420/NV12/I444, faixa e matriz corretas) e `obs_source_output_audio` (float planar), com timestamps de `os_gettime_ns()` no instante decidido pelo jitter buffer (áudio em linha do tempo contínua). |

### Como usar

1. **Pareie** o celular no dock (o BSP usa o mesmo token; ele não trafega: só uma prova HMAC). Celular e PC na mesma rede.
2. No cartão do celular, clique **"Adicionar ao OBS"** (o botão principal, vermelho): cria a fonte `BSP - <aparelho>` (ou **reutiliza** a existente, sem duplicar; se já estiver na cena, o botão fica desabilitado e o cartão diz onde ela está). Também dá para criar manualmente: *Fontes > + > BDSM (BSP)*.
3. Propriedades da fonte: **Celular** (lista dos celulares `_bsp._tcp` achados, pelo nome), **Endereço manual** (opcional; tem prioridade), **Latência** (*baixa latência* mín. 40 ms, *equilibrado* 80 ms [padrão], *estável* 150 ms), botão **Reconectar agora** e o texto **Estado** (Procurando, Conectando, Autenticando, Conectado, Recebendo 1920x1080 a 30 fps..., SEM SINAL, Reconectando em N s e o motivo).
4. O cartão do dock mostra **BSP: Desligado** (não há fonte BSP do celular), **Aguardando** (fonte existe, sem vídeo) ou **Recebendo | RTT | perda | Mbps | resolução**. **Tally automático da fonte BSP** (sem NDI; regra completa em `core/tally.hpp`): a fonte criada pelo dock guarda a chave do celular no Link (`link_key` = `IP:porta`) e casa só com aquele celular, enquanto o **Celular** da fonte não for trocado; uma fonte criada pelo painel do OBS (ou com o Celular trocado) casa pelo nome `BDSM (<bspStreamName>)` que o celular publica no LinkState, **só se um único celular da lista usar aquele nome** (dois com o mesmo nome: nenhum acende; use o mapeamento manual). O mapeamento manual continua tendo prioridade; se o celular ainda não tinha um, a fonte BSP vira o mapeamento (como antes).
5. O atraso de reprodução é `max(alvo adaptativo, latencyMs do WELCOME)`, com alvo `max(mínimo do preset, 2 x jitter + 5 ms)` limitado a [40, 250] ms (sobe na hora, desce no máximo 10 ms/s). **O `latencyMs` do WELCOME é um piso**: com a fonte anunciando 80 ms, o preset "baixa latência" não passa de 80 ms.
6. **Sem quadros por mais de 2 s**: "SEM SINAL" (o vídeo é desativado: a fonte fica vazia, e o texto de Estado explica). Se a sessão continua viva mas sem mídia por 8 s (e o celular não mandou STOP), reconecta com recuo exponencial de **1 a 15 s**. `ERROR AUTH`/não pareado: tenta de novo só a cada 15 s.
7. Ao fechar o OBS ou apagar a fonte, o plugin envia BYE, fecha os sockets e **junta a thread de mídia** antes de liberar a fonte (`detach()` sob mutex impede que a thread toque numa fonte já destruída; `OBS_FRONTEND_EVENT_EXIT` e `obs_module_unload` encerram todas as sessões).

### Decodificação: libavcodec do OBS (decisão com evidências)

**Decisão: libavcodec (FFmpeg) do `obs-deps`, ligado em tempo de compilação e usando as DLLs que o próprio OBS já traz em runtime. Media Foundation não é usado.** Evidências consultadas (04 a 07/10/2026):

- `buildspec.json`: `prebuilt` = obs-deps **2026-07-15** (SHA-256 `6f90e959...`). O `windows-deps-2026-07-15-x64.zip` (66 679 471 bytes; lido por HTTP *Range*, sem baixar tudo) contém `include/libavcodec/avcodec.h`, `include/libavutil/ffversion.h` = **`n8.1.2`**, `include/libavcodec/version.h` = **libavcodec 62.28.102**, as bibliotecas de importação `lib/avcodec.lib`, `avutil.lib`, `swscale.lib`, `swresample.lib` e as DLLs `bin/avcodec-62.dll`, `avutil-60.dll`, `swscale-9.dll`, `swresample-6.dll`. O prefixo desse pacote já está no `CMAKE_PREFIX_PATH` pelo template, então `find_path`/`find_library` o acham.
- `deps.ffmpeg/99-ffmpeg.ps1` do obs-deps (tag 2026-07-15): FFmpeg **8.1.2** com `--enable-gpl --enable-version3 --enable-libx264 --enable-libopus ... --enable-shared` e **sem** `--disable-decoders`/`--disable-everything`: todos os decodificadores nativos estão presentes.
- OBS 32.2.2 instalado: `C:\Program Files\obs-studio\bin\64bit\avcodec-62.dll` com `FileVersion 62.28.102` / `ProductVersion n8.1.2` (idêntico ao do obs-deps) e as strings `h264`, `hevc`, `aac`, `aac_latm`, `opus`, "H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10", "HEVC (High Efficiency Video Coding)", "AAC (Advanced Audio Coding)", "Opus (Opus Interactive Audio Codec)". Ou seja: **H.264, HEVC, AAC e Opus decodificam**.
- Resolução em runtime: `libobs/util/platform-windows.c` (tag 32.2.2), `os_dlopen`, carrega plugins com `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`; `DEFAULT_DIRS` inclui a pasta do aplicativo (`bin\64bit`, onde ficam as DLLs do FFmpeg). Logo o plugin **pode usar as DLLs do OBS** e **nenhuma DLL do FFmpeg é empacotada** (nem no ZIP, nem no instalador): não há questão de licença/origem a confirmar além de a licença do plugin (GPL-2.0-or-later, como o OBS) ser compatível com o FFmpeg GPL do obs-deps.
- Para o plugin não deixar de carregar se um OBS futuro trouxer outro FFmpeg (outro número major nas DLLs), o link usa **delay-load** (`/DELAYLOAD:avcodec-62.dll` etc.) e `ffmpeg_available()` testa as DLLs em runtime: sem elas o dock e o tally seguem funcionando e a fonte BSP avisa "sem decodificador".
- Decodificação de baixa latência: `AV_CODEC_FLAG_LOW_DELAY`, `AV_CODEC_FLAG2_FAST`, `thread_count = 2` com `FF_THREAD_SLICE` (o paralelismo por quadro adicionaria quadros de atraso), pacote com `AV_INPUT_BUFFER_PADDING_SIZE`. Saída I420/NV12/I444 vai direto às planas do `obs_source_frame2`; outros formatos passam pelo `swscale` para I420. AAC usa o `AudioSpecificConfig` do WELCOME como `extradata`; o Opus ganha um `OpusHead` sintetizado.
- Plano B (não implementado): decodificadores MFT do Windows (H.264 e AAC vêm com o Windows; **HEVC depende da extensão "HEVC Video Extensions" da Microsoft**). Só valeria a pena se o FFmpeg do OBS saísse do caminho.

### Segurança

- O token e o `Kt` nunca são logados nem enviados; só `Kt` fica em memória durante a sessão (a cópia do token usada na sessão é zerada logo após o hash). O log não contém IP do receptor.
- Mídia cifrada por padrão (AES-128-GCM, chave por sessão `HKDF-SHA256(Kt, nonceR||nonceS, "BSP v2 key"||sessionId)`). O plugin sempre pede `aead=true` (o app recusa `aead=false` salvo o modo de depuração dele). **Se a fonte mesmo assim devolver `aead=false`, o plugin aceita, mas registra um aviso e mostra "SEM criptografia"**; sem AEAD o único filtro é o IP do remetente. Pacote com tag inválida ou repetido é descartado e contado.
- Todas as entradas externas (JSON, RTP, retorno) passam por parsers com limites e por testes de fuzz determinísticos (`tests/test_bsp_fuzz.cpp`).

### Testar sem celular: simulador da fonte

`scripts-python/bsp_source_sim.py` (stdlib; precisa do `ffmpeg` só para gerar a mídia de teste) implementa a **fonte** do BSP v2: servidor de controle, WELCOME, RTP H.264 (STAP-A, FU-A) e AAC-hbr, **AES-128-GCM em Python puro** (validado com vetores NIST/RFC e cruzado com o `crypto` do Node), PLI, SR, heartbeat, mDNS opcional (`--mdns`) e injeção de perda/reordenação/duplicatas/jitter. Exemplo:

```
py -3 scripts-python/bsp_source_sim.py --token meu-token --mdns --name Scorpio
```

Para usá-lo com o plugin real, pareie no dock um "celular" cujo token seja o mesmo (ou use `--no-auth`) e crie a fonte BSP com o endereço manual `127.0.0.1` (ou deixe o mDNS achá-lo). Teste automatizado do `core/` ponta a ponta (sem OBS): `bash tools/run-bsp-e2e.sh` (compila `tools/bsp_core_client.cpp`, sobe o simulador em 7 cenários e confere quadros, áudio, autenticação e SR; no cenário de 3% de perda compara o receptor sem recuperação, só com NACK, só com FEC e com os dois). As capturas do simulador em `tests/data/bsp_capture_*.{bin,json}` alimentam os testes unitários (hash de cada quadro/AU).

### Limites e decisões onde a especificação é ambígua

Fase 2 (2026-12-07): o receptor anuncia `nack=true`/`fec=true`, pede retransmissão por prazo, reconstrói perdas pela FEC XOR e envia o `delayGradUs` real no REPORT (o bitrate adaptativo fica no celular). No simulador, com 3% de perda, a entrega de quadros subiu de cerca de 34% para cerca de 97% (5 sementes). Ainda não implementados: tally pelo BSP (continua pelo Link) e vários receptores por fonte. Uma perda que nem o NACK nem a FEC recuperam ainda **congela** o vídeo até o próximo IDR (o PLI o antecipa). HEVC e Opus têm desempacotador e decodificador, mas só foram testados em unidades (o simulador gera H.264/AAC).

| Ponto | O que o receptor faz (o app do celular precisa seguir igual) |
| :-- | :-- |
| Prova do HELLO | `proof = base64(HMAC-SHA256(Kt, nonceR \|\| "BSP-HELLO"))`. A spec traz `'HELLO'` no exemplo JSON e `"BSP-HELLO"` no texto; vale o texto. `Kt` = **32 bytes brutos** de `SHA-256(token UTF-8)`. O app usa o hash dos bytes UTF-8 do texto do token (spec 0.1, item 1): mesmo cálculo. |
| `salt32` / chave | `HKDF-SHA256(ikm=Kt, salt=nonceR(16)\|\|nonceS(16), info="BSP v2 key"\|\|sessionId[u32 big-endian], L=20)`: `K = OKM[0..16)`, `salt32 = OKM[16..20)`. Nonce GCM = `salt32 \|\| ssrc(u32 BE) \|\| (rollover*65536+seq)(u32 BE)`; rollover começa em 0 no 1º pacote enviado. |
| Formato do SR | O app envia pelo **controle** `{"type":"SR","ntpSec","ntpFrac","video":{ssrc,rtp,packets,octets},"audio":{...}}` a cada 1 s (spec 0.1, item 5): é o formato lido. O formato simples `{"ntpMs","vrtp","artp"}` (usado antes pelo simulador) também é aceito. RTCP SR em claro na mídia só vale **sem AEAD**. Sem SR, A/V alinham só pela chegada. |
| Prova da fonte | O WELCOME traz `auth.proof = HMAC-SHA256(Kt, nonceR \|\| nonceS \|\| "BSP-WELCOME")` (spec 0.1, item 3): o plugin **confere** (autenticação mútua) e recusa a sessão se não bater; se faltar, só registra um aviso. |
| Retorno binário | Cabeçalho `'B','F', version=2, type(u8), len(u16 little-endian) = tamanho do corpo`; REPORT = 16 bytes na ordem da spec. |
| Heartbeat | O receptor envia HEARTBEAT 1/s e **responde HEARTBEAT_ACK a qualquer HEARTBEAT da fonte**. Queda após 5 s sem ACK. |
| `latencyMs` | Piso do atraso de reprodução (spec 8: "o maior"). |
| Marcador do áudio | O receptor ignora o bit M do áudio (a RFC 3551 e a 3640 divergem; o simulador marca todos). |
| Datagrama máximo | Spec: 1252 bytes, mas 12 + 1200 + 16 = 1228. O receptor aceita datagramas de até 1252+. |
| Conjuntos de parâmetros | SPS/PPS faltando num IDR são repostos do WELCOME; perda de **qualquer outro** pacote dentro do quadro descarta o quadro (inclusive uma SEI). |
| Erros | Linha > 8 KiB ou JSON inválido: o receptor fecha e reconecta (a spec não nomeia o código de erro para isso). |
| FORMAT | Reinicia depacketizador e decodificadores (mantém a chave de sessão) e espera um IDR. |

## Migrar do script Python (`obs-plugin/`)

- **NÃO use o script Python e o plugin nativo ao mesmo tempo:** os dois calculam e **enviam `TALLY_UPDATE`**
  para o mesmo celular e brigariam pelo estado do tally (a borda do celular piscaria entre valores). O plugin não detecta
  o script: **remova** o script antes de usar o dock.
- Para migrar: em *Ferramentas > Scripts*, **remova** `bdsm_link_obs.py`; instale o plugin; adicione/pareie os celulares
  de novo no dock.
- Os dois **não compartilham** configuração: o script guarda em `plugin_config\bdsm_link\`, o plugin em
  `plugin_config\bdsm-link\`, cada um com seu próprio `clientId`. O celular vai listar os dois clientes pareados;
  revogue o antigo (do script) no app se não for mais usá-lo.

## Solução de problemas

| Sintoma | O que verificar |
| :-- | :-- |
| O dock não aparece | O plugin deve estar em `...\obs-studio\plugins\bdsm-link\bin\64bit\bdsm-link.dll`. Veja *Ajuda > Arquivos de log > Ver o log atual* e procure `[bdsm-link]` / erros de carregamento (DLL do Qt ausente ou versão incompatível do OBS). Ative em *Exibir > Painéis (Docks)*. |
| "Erro: Sem conexão com IP:8080" | Celular e PC na mesma rede/VLAN? LinkServer ligado no app? Firewall do PC bloqueando saída? Teste `http://IP:8080/` no navegador. |
| "HTTP 429" ao parear | Já existe pedido pendente deste PC, 3 pedidos pendentes, ou o pedido foi recusado há menos de 5 s. O plugin espera 6/12/24 s e tenta de novo (até 3 vezes). |
| "Pedido recusado" / "expirou" | Aprove no celular em até 90 s e confira o código de 4 dígitos. |
| "Aprovado, mas o token não foi entregue" | O token só é entregue uma vez; clique **Parear de novo**. |
| Fica "Desconectado... nova tentativa em N s" | Reconexão automática com backoff 1, 2, 4... até 30 s. O app pode estar fechado ou o aparelho em modo de economia de energia. |
| Voltou a "Não pareado" sozinho | O operador revogou o acesso (fechamento WS 1008 / HTTP 401). Pareie de novo. |
| Tally sempre FORA | Fonte BSP: foi criada pelo dock ("Adicionar ao OBS")? Senão, o celular publica o `bspStreamName` (app atualizado, BSP ligado) e não há outro celular com o mesmo nome na lista? Fonte NDI: o NDI está ligado no celular? A fonte do DistroAV existe e está **visível** na cena do Programa? O nome da fonte NDI no OBS é `MÁQUINA (nome)`? Senão, use o seletor **Fonte NDI do OBS** no cartão. Prévia exige Modo Estúdio. |
| O seletor de fonte NDI está vazio | DistroAV não instalado ou nenhuma fonte "NDI Source" criada no OBS. Use **Adicionar fonte NDI à cena atual**. |
| Cartão diz "DistroAV: não encontrado" | O DistroAV precisa estar **instalado e carregado**: ele não carrega sem o **NDI Runtime** (<https://ndi.video/tools/>). Veja o log do OBS (procure `[distroav]`), instale o runtime e **reinicie o OBS**. O botão "Como instalar o DistroAV" abre o guia oficial. |
| O botão "+ NDI" está desabilitado | Sem DistroAV; ou o NDI está desligado no celular (sem `ndiStreamName`); ou a fonte já está na cena atual (o cartão diz qual). |
| A fonte foi criada mas está sem vídeo | Confira em *Propriedades* da fonte (DistroAV) se o nome NDI aparece na lista (celular e PC na mesma rede, NDI ligado, firewall/mDNS liberados). O nome criado é `BDSM (<nome>)`; se o NDI do seu celular anuncia outra máquina, escolha a fonte certa na lista do DistroAV (o tally continua casando pelo "(nome)"). |
| Tally "preso" em PRÉVIA durante um fade | É o esperado: o destino só vira NO AR quando a transição termina (ver "Usar o dock", item 5). |
| "Procurar na rede" não acha nada | O app registra `_bdsm._tcp` por NSD; redes que bloqueiam multicast/mDNS (guest Wi-Fi, alguns roteadores) não funcionam. Digite o IP. |
| Tally piscando | Provavelmente o script Python **também** está carregado. Remova-o. |
| BSP: "Celular não pareado" | Pareie o celular no **dock** (o BSP usa o token do pareamento). A fonte procura o token pelo IP do celular e, se o IP mudou, pelo nome do aparelho. |
| BSP: "Token recusado" | O operador revogou o acesso ou o celular foi pareado de novo: pareie outra vez no dock; a fonte tenta a cada 15 s. |
| BSP: lista de celulares vazia / "Procurando o celular" | O app precisa estar com o BSP ligado (a fonte só se anuncia enquanto habilitado) e a rede deixar passar mDNS (UDP 5353). Use o **Endereço manual** (`IP` ou `IP:7070`). O Windows pergunta pela primeira vez se o OBS pode usar a rede: permita em **rede privada**. |
| BSP: conecta, mas "Sem vídeo (firewall do Windows bloqueando o UDP?)" | O controle (TCP) funciona e a mídia (UDP para uma porta efêmera do `obs64.exe`) não chega: libere o OBS no Firewall do Windows (rede privada) e confira se o celular e o PC estão na mesma sub-rede (isolamento de clientes no Wi-Fi bloqueia). |
| BSP: "SEM SINAL" | Nenhum quadro há mais de 2 s. Se o celular pausou (STOP), a fonte espera; senão reconecta sozinha (1 a 15 s). Veja o motivo no texto de estado e no log (`[bdsm-link]`). |
| BSP: imagem congela por instantes | Perda que o NACK e a FEC não recuperaram (rajadas longas, ou o celular sem a Fase 2): o quadro perdido faz o receptor esperar o próximo IDR (o PLI o pede; até 2 s). Wi-Fi 5 GHz, menos bitrate ou mais latência ajudam. |
| BSP: "SEM criptografia" | A fonte negociou `aead=false`; ligue a criptografia no app. |
| BSP: "Codec não suportado (sem decodificador FFmpeg?)" | O plugin não achou `avcodec-62.dll`/`avutil-60.dll`/`swscale-9.dll` (um OBS com outra versão do FFmpeg). O dock e o tally seguem normais. Veja o log: `decodificador FFmpeg: ...`. |

## Desenvolvimento

```

  CMakeLists.txt  CMakePresets.json  buildspec.json   (template oficial adaptado)
  cmake/  .github/scripts/                              (template oficial)
  core/        lógica pura, só std (sem OBS, sem Qt): json, link_state, tally (NDI e BSP), ndi_link (decisão
               de criar/reutilizar a fonte DistroAV), source_naming (nomes de fonte neutros, usados pelo BSP e
               pelo NDI), ws_codec, pairing_proto, mdns, secret_store (DPAPI), util (backoff, endpoint)
  tests/       197 testes (mini-framework próprio, sem dependências): casos do Python (tally, LinkState,
               backoff, WebSocket, mDNS, storage) + transição do tally + tally automático do BSP +
               integração DistroAV (ndi_link) + nomes de fonte (source_naming)
               + BSP (crypto, proto, rtp, depack, jitter, pipeline com capturas reais, session, fuzz)
  src/         camada Qt/OBS: plugin-main, bdsm_dock, device_manager, link_connection,
               mdns_discovery, obs_scene_graph, obs_ndi_integration, tally_controller
  data/locale/ en-US.ini, pt-BR.ini
  installer/   bdsm-link.iss (Inno Setup)
  tools/       run-core-tests.sh, run-bsp-e2e.sh + bsp_core_client.cpp (E2E do core contra o simulador),
               syntax-check.sh + fetch-syntax-headers.py (g++ -fsyntax-only contra OBS/FFmpeg/Qt reais)
  (BSP)        core/bsp_*.{hpp,cpp}: crypto (CNG + referência portátil), proto, rtp, depack, jitter, pipeline,
               session, feedback, link | src/bsp_*.{hpp,cpp} (decoder, media_worker, stream_session, manager,
               browser, source) e obs_bsp_integration.* | scripts-python/bsp_source_sim.py | tests/data/
```

Arquitetura: tudo roda na **thread da UI do Qt** (I/O assíncrono: `QTcpSocket`, `QNetworkAccessManager`,
`QUdpSocket`, `QTimer`); nenhuma thread própria. Os callbacks do `obs-frontend-api` só enfileiram um slot
(`Qt::QueuedConnection`); o cálculo do tally lê o grafo de cenas por **nome** e libera toda referência `obs_*`.
Tally recalculado nos eventos de cena/prévia/Modo Estúdio/coleção/lista de cenas/fim de transição e por um timer de
segurança de 1 s (a visibilidade de itens não gera evento).

Rodar os testes da lógica pura **sem OBS e sem Qt** (precisa só de um compilador C++17):

```
# Windows com MSYS2/MinGW (Git Bash):   bash tools/run-core-tests.sh
# ou com CMake (qualquer SO):
cmake --preset tests-only && cmake --build --preset tests-only && ctest --preset tests-only
```

Observação (Git Bash no Windows): se o `.exe` de teste "não rodar" (código 127), é o PATH sem as DLLs do MinGW;
adicione `C:\msys64\ucrt64\bin` ao PATH (o script já tenta).

Compilar o plugin localmente exige Visual Studio 2022 + CMake 3.28+; o CMake baixa OBS/deps/Qt para `.deps/`:
`cmake --preset windows-x64` e `cmake --build --preset windows-x64`.

Criar uma release: `git tag v1.0.0 && git push origin v1.0.0` (o workflow publica ZIP e instalador).

### macOS e Linux

Fora do escopo: o `buildspec.json` só tem os hashes do Windows x64 e os presets de macOS/Linux foram removidos.
A lógica (`core/`) é portável e roda os testes no Linux no CI (job `core-tests`). O token no macOS/Linux ficaria
em `bdsm_link.json` com `chmod 600` como **stub claramente marcado** (`plain:` base64, não é criptografia); o ideal
seria Keychain/libsecret. Para suportar: adicionar hashes `macos`/`ubuntu` ao `buildspec.json`, trazer os presets e
scripts do template e trocar o armazenamento do token.

## Pontos de maior risco de erro (revisão estática) e o que o 1º run do CI deve revelar

Conferidos contra os headers do OBS 32.2.2 (assinaturas): `obs_frontend_add_dock_by_id(id, title, void *widget)`,
`obs_frontend_remove_dock` (não usada: o OBS destrói o dock com a janela), `obs_frontend_add/remove_event_callback`,
`obs_frontend_get_current_scene`/`get_current_preview_scene` (referência a liberar com `obs_source_release`),
`obs_frontend_preview_program_mode_active`, `obs_scene_enum_items(scene, bool(*)(obs_scene_t*, obs_sceneitem_t*, void*), void*)`,
`obs_sceneitem_visible/is_group/group_get_scene/get_source`, `obs_enum_sources(bool(*)(void*, obs_source_t*), void*)`,
`obs_source_get_unversioned_id`, `obs_source_get_settings`, `obs_data_get_string`, `obs_module_config_path`,
`OBS_DECLARE_MODULE`/`OBS_MODULE_USE_DEFAULT_LOCALE`. As unidades de tradução que usam só a API do OBS passaram em
`-fsyntax-only` com g++. **Mesmo assim, o que pode falhar:**

1. **Registro do dock no OBS 32** (maior risco funcional): `obs_frontend_add_dock_by_id` é chamado em
   `obs_module_post_load` (não em `obs_module_load`) com um `QWidget*` (o OBS cria o `QDockWidget`). Se o dock não
   aparecer ou o layout salvo não restaurar, teste chamar em `obs_module_load` ou no evento `FINISHED_LOADING`.
   O `id` é fixo (`bdsm-link-dock`) e não pode repetir.
2. **Qt6 do `obs-deps`**: compila-se contra Core/Widgets/**Network** (existem no `qtbase`). `QNetworkRequest::setTransferTimeout`
   está com `std::chrono::milliseconds` (forma atual do Qt 6.11; se o CI reclamar, troque por `int`). AUTOMOC dos
   headers com `Q_OBJECT` (mesmo nome do `.cpp`) deve funcionar; se aparecer "undefined reference to vtable", confira
   `target_sources`/AUTOMOC.
3. **WebSocket manual sobre `QTcpSocket`** (substitui o `QWebSocket`, indisponível): a lógica do protocolo é testada,
   mas o transporte (handshake pelo `connected`/`readyRead`, fechamento, timeouts de 5 s/15 s) só vale com um celular
   real. Atenção ao handshake `Sec-WebSocket-Accept` e ao fechamento `1008` (revogado).
4. **DPAPI** (`CryptProtectData`/`CryptUnprotectData`, `crypt32`): testado no Windows local (round-trip OK com g++/MinGW);
   no MSVC o risco é só de link (`crypt32` já vem de `target_link_libraries(bdsm-core PUBLIC crypt32)`).
5. **Dependências do template com OBS 32.2.2**: o `buildspec.json` foi atualizado à mão (versões/hashes do próprio
   `CMakePresets.json` do OBS 32.2.2). Se o download falhar na verificação SHA-256, confira os hashes; se o passo de
   compilar o libobs falhar, pode ser um desencontro entre os scripts do template (31.x) e o OBS 32.
6. **Avisos do MSVC** (`/W3`): `std::filesystem::u8path`, conversões `size_t` -> `int`. Não são erros enquanto
   `CMAKE_COMPILE_WARNING_AS_ERROR` estiver `false`.
7. **Ciclo de vida no encerramento**: o dock (dono: OBS) guarda `QPointer` para o gerenciador; o gerenciador para tudo
   em `OBS_FRONTEND_EVENT_EXIT`. Se o OBS travar ao fechar, é aqui que se olha.
8. **Instalador**: o runner do GitHub já traz o Inno Setup 6; se não, o workflow instala via Chocolatey. O arquivo de
   idioma `BrazilianPortuguese.isl` precisa existir na instalação do Inno (vem no instalador oficial). O `.iss` agora tem
   uma seção `[Code]` (Pascal Script) com a página de pré-requisitos: **nunca foi compilada**; erros de sintaxe aparecem
   no passo do ISCC. O arquivo é salvo em UTF-8 **com BOM** (necessário para os acentos). O passo "Teste de fumaca do
   instalador" instala (`/VERYSILENT /DIR=...`, como administrador) numa pasta temporária, confere o layout e desinstala.
9. **Integração DistroAV (API do OBS)**: `obs_source_create("ndi_source", ...)` + `obs_scene_add` só foi validado por
   sintaxe. Dependências de comportamento: (a) o DistroAV registra `ndi_source` **somente** se o NDI Runtime carregar;
   (b) o nome NDI criado é `BDSM (<ndiStreamName>)` — se o celular, na prática, anunciar outra "máquina" (a parte antes dos
   parênteses), a fonte criada ficará sem sinal até o usuário escolher o nome na lista do DistroAV (o tally não é afetado);
   (c) a fonte entra com tamanho/posição padrão; (d) o detector "DistroAV instalado" usa `obs_enum_source_types`, não arquivos.
10. **Tally em transição**: assume-se (conferido no código do OBS 32.2.2, `OBSBasic_Transitions.cpp`) que o OBS troca
    "cena do programa" para o destino **no início** da transição e que o canal de saída 0 é a transição
    (`obs_transition_is_active` + lado A = origem). No Modo Estúdio com "duplicar cenas" a origem é uma cópia privada, não
    resolvível por nome: nesse caso vale a regra normal (sem PREVIEW antecipado). Só o OBS real confirma.

### Riscos do BSP (o que só o 1º run do CI e o OBS real revelam)

O BSP foi escrito **sem nenhuma compilação MSVC e sem rodar no OBS**. Conferido: `core/` compilado e testado (166 testes, `-Wall -Wextra -Wpedantic` sem avisos), cliente de integração ao vivo contra o simulador e `-fsyntax-only` da camada Qt/OBS/FFmpeg com os headers reais. Pode falhar:

1. **Link/FFmpeg no CI**: `find_library(avcodec avutil swscale)` e `find_path(libavcodec/avcodec.h)` dependem do prefixo do obs-deps estar em `CMAKE_PREFIX_PATH`; se não acharem, o CMake só avisa e a fonte compila **sem decodificador**. `/DELAYLOAD` + `delayimp.lib`: erro de link possível (`LNK4199` é inofensivo). Os nomes das DLLs (`avcodec-62` etc.) estão fixos no CMake e em `bsp_decoder.cpp`.
2. **ABI do FFmpeg**: o plugin liga contra o FFmpeg 8.1 do obs-deps; um OBS futuro com outro FFmpeg desativa só a fonte BSP (delay-load), mas não foi testado.
3. **Avisos do MSVC** (`/W3`) em código novo (conversões `size_t`/`int`, `int64_t`): não são erros enquanto `CMAKE_COMPILE_WARNING_AS_ERROR=false`.
4. **`bsp_crypto_win.cpp`** (CNG): testado com o g++/MinGW (bate com a implementação de referência e com os vetores NIST/RFC); com o MSVC o risco é de cabeçalhos (`bcrypt.h`/`NTSTATUS`).
5. **Threads**: a thread de mídia usa `QUdpSocket::waitForReadyRead` fora de qualquer loop de eventos (suportado pelo Qt) e chama `obs_source_output_video2/audio` direto da thread de mídia (permitido pelo libobs para fontes assíncronas). Se aparecer travamento ao fechar a fonte/OBS, olhe `BspSink::detach()`, `BspManager::shutdown()` e a ordem de `destroy()`.
6. **Sincronismo e latência reais** dependem do OBS: os timestamps de vídeo são o relógio do OBS no instante da saída e o áudio usa linha do tempo contínua; **não medimos A/V nem a latência vidro a vidro**. Se a imagem ficar atrasada em relação ao som, ajuste *Sync Offset* nas propriedades avançadas de áudio; se sobrar buffering do OBS, considere `obs_source_set_async_unbuffered(source, true)` (não ativado).
7. **mDNS**: a escuta de 224.0.0.251:5353 compartilha a porta com o serviço mDNS do Windows (`ShareAddress`); em redes que bloqueiam multicast só o endereço manual funciona. O app do celular precisa responder à consulta com o bit *unicast-response* (como o `_bdsm._tcp` do NSD) ou anunciar em multicast.
8. **Firewall**: a 1ª conexão faz o Windows perguntar se o `obs64.exe` pode receber UDP (o instalador **não** mexe no firewall).
9. **O app do celular**: o código do app foi **lido** (não executado): prova do HELLO, prova da fonte, HKDF/`salt32` e retorno binário batem com o do plugin (o teste `bsp_crypto_cross_vector_with_the_android_app` usa o vetor cruzado do `BspCryptoTest.kt`), e o SR do app é lido. A interoperabilidade real (rede, AEAD no aparelho, mDNS do NSD) só se confirma com o celular.

## Checklist de testes manuais no OBS real

- [ ] Instalador (administrador, padrão) cria `C:\ProgramData\obs-studio\plugins\bdsm-link\bin\64bit\bdsm-link.dll` e `data\locale\*.ini`.
- [x] Testado: copiar o plugin para `C:\ProgramData\obs-studio\plugins\bdsm-link` carregou o dock e o tally no OBS 32.2.2; em `%APPDATA%\obs-studio\plugins` não carregou.
- [ ] Página **Pré-requisitos**: aparece se faltar DistroAV/NDI Runtime ou com o OBS aberto; deixa continuar; links corretos.
- [ ] Desinstalar pelo Windows remove os arquivos (e não apaga o token).
- [ ] O OBS abre sem erro; o log mostra `[bdsm-link] plugin carregado` e `dock registrado`.
- [ ] *Exibir > Painéis (Docks) > BDSM Link* existe; o dock pode ser acoplado/flutuante e **o layout persiste** após reiniciar.
- [ ] Strings em português (e em inglês trocando o idioma do OBS).
- [ ] **Adicionar** IP válido e inválido (mensagem de erro); **Procurar na rede** acha o celular (ou falha sem travar a UI).
- [ ] **Parear:** código de 4 dígitos igual nos dois lados; aprovar conecta; **recusar** mostra "Pedido recusado"; deixar
      expirar mostra "expirou"; clicar de novo logo após recusar trata o 429 (espera e tenta).
- [ ] Reiniciar o OBS: reconecta sozinho **sem** novo pareamento (token DPAPI lido).
- [ ] Telemetria atualiza a ~2 Hz: trocar lente, fonte (Câmera/USB/Sony), FPS e iniciar/parar gravação no celular.
- [ ] **Bateria < 20%** (simule/espere): valor vermelho, aviso no topo, linha no log; só uma vez (histerese 25%).
- [ ] **Adicionar fonte NDI à cena atual** (DistroAV instalado): cria `BDSM - <aparelho>`; o vídeo aparece; clicar de novo
      **não duplica**; em outra cena **reutiliza** a mesma fonte (o cartão lista as cenas); sem DistroAV: botão desabilitado + "Como instalar".
- [ ] Fonte NDI do DistroAV `BDSM (<nome>)` na cena do Programa: celular acende **vermelho**; trocar de cena: apaga.
- [ ] **Transição (fade)** em Modo Estúdio e fora dele: origem fica NO AR até o fim; destino fica PRÉVIA e vira NO AR no fim.
- [ ] Indicador global "x celulares NO AR" confere; fechar o OBS apaga a borda do celular (envia OFF).
- [ ] **Modo Estúdio:** cena em Prévia: **verde**; cortar: vermelho. Cena **aninhada**, **grupo** e item **oculto** (não conta).
- [ ] **Mapeamento manual** da fonte NDI no seletor funciona e persiste após reiniciar.
- [ ] Dois celulares simultâneos com tallys independentes.
- [ ] **Revogar** o acesso no celular: o dock volta a "Não pareado" e (auto) pede novo pareamento.
- [ ] Desligar o Wi-Fi do celular / fechar o app: "Desconectado... reconectando"; ao voltar, reconecta e **reenvia o tally atual**.
- [ ] **Esquecer** e **Remover** apagam o token (o arquivo `bdsm_link.json` não contém o token em texto puro).
- [ ] O token **não** aparece no log do OBS nem na UI.
- [ ] Fechar o OBS sem travar; reabrir.
- [ ] Com o script Python **removido**, confirmar que só o plugin envia tally.

### Checklist BSP (OBS 32 + celular com o BSP ligado)

- [ ] O log mostra `fonte BSP registrada (id bdsm_bsp_source); decodificador FFmpeg: sim` e *Fontes > + > BDSM (BSP)* existe.
- [ ] Celular **pareado** no dock; **Adicionar fonte BSP à cena atual** cria `BSP - <aparelho>`; clicar de novo **não duplica**; em outra cena **reutiliza**; o cartão mostra Desligado -> Aguardando -> Recebendo.
- [ ] Propriedades da fonte: o celular aparece na lista (mDNS); o endereço manual funciona; trocar o preset muda o atraso; **Reconectar agora** reconecta.
- [ ] Vídeo H.264 aparece, cores corretas (BT.709/601, faixa), sem tela verde/rosa; áudio AAC toca e **sincroniza** com o vídeo (medir com palma/flash).
- [ ] Estado "Recebendo ... RTT ... perda ... Mbps" coerente com o app; criptografia ligada (não aparece "SEM criptografia").
- [ ] Desligar o Wi-Fi do celular: "SEM SINAL" em ~2 s e reconexão com recuo 1 a 15 s; ao voltar, volta a receber sozinho. Fechar o app do celular: reconecta ao reabrir.
- [ ] Girar o aparelho: a fonte **não** reinicia a sessão (quadro fixo com barras); mudança de resolução (`FORMAT`) reinicia só o decodificador.
- [ ] Revogar o acesso no celular: "Token recusado", sem travar o OBS.
- [ ] Fechar o OBS e remover a fonte com a sessão ativa: **sem travar**, sem processo `obs64.exe` preso.
- [ ] Duas fontes BSP (dois celulares) ao mesmo tempo; um terceiro receptor recebe `BUSY`.
- [ ] 2 horas contínuas; uso de CPU do `obs64.exe`; latência vidro a vidro (cronômetro) em 5 GHz.

## Licença

GPL-2.0-or-later (o plugin é vinculado ao libobs, GPL-2.0-or-later). Texto em [`LICENSE`](LICENSE).
Estrutura de build derivada do [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) (GPL-2.0).

## Script Python de referência

A pasta [`scripts-python/`](scripts-python/) guarda a primeira implementação do BDSM Link para o OBS, em Python puro (funciona no OBS via *Ferramentas > Scripts*), com 68 testes e um celular simulado (`tests/fake_phone.py`) que segue o protocolo do app. Serve como referência do protocolo e para testar sem celular. **Não use o script junto com o plugin nativo**: os dois enviam tally.
Testes: `py -3 -m unittest discover -s scripts-python/tests -v`.
