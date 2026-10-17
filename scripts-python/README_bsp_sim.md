# Receptor BSP simulado (`bsp_receiver_sim.py`)

Receptor de teste do **BSP v2** (protocolo próprio de vídeo e áudio do celular para o OBS; norma em
`.docs/BSP_ESPECIFICACAO.md` do app BDSM). Serve para exercitar a **fonte no celular** antes de o plugin do OBS
existir. Só biblioteca padrão; o AES-GCM usa o pacote `cryptography` **se já estiver instalado** (nada é instalado
por este script); o `ffmpeg` é opcional.

## O que faz

1. (opcional) descobre a fonte por mDNS `_bsp._tcp` (`--discover`) ou usa `--host/--port` (padrão 7070);
2. controle TCP: `HELLO` com prova `HMAC-SHA256(Kt, nonceR || "BSP-HELLO")`, `Kt = SHA-256(token)`; confere a prova da
   fonte no `WELCOME`; deriva a chave de sessão (HKDF-SHA256) e responde `READY`;
3. recebe vídeo H.264 (NAL único, STAP-A, FU-A) e áudio AAC (RFC 3640), decifra o AEAD AES-128-GCM, valida
   sequência (perda, duplicata, reordenação, janela anti-repetição) e jitter;
4. retorno UDP na `feedbackPort`: `REPORT` a cada 250 ms e `PLI` sob pedido (`--pli-at N`);
5. grava `video.h264` (Annex-B) e `audio.aac` (ADTS) na pasta `--out`, imprime estatísticas por segundo e, havendo
   ffmpeg (no PATH ou em `C:\Users\mauri\AppData\Local\ffmpeg\bin`), gera `bsp_check.mp4` e roda o `ffprobe`.

## Uso

O token **só** vem da variável de ambiente `BSP_TOKEN` (nunca por argumento, nunca impresso). É o token que o
celular entregou no pareamento do BDSM Link (o plugin o guarda; aqui você o informa à mão).

```powershell
$env:BSP_TOKEN = "<token do pareamento>"
python bsp_receiver_sim.py --discover --duration 20 --out saida --client-id <clientId do pareamento>
python bsp_receiver_sim.py --host 192.168.0.20 --duration 20 --pli-at 5
python bsp_receiver_sim.py --host 192.168.0.20 --probe-auth        # SEM token: espera ERROR AUTH e fechamento em até 4 s
```

- `--client-id` precisa ser o `clientId` do pareamento (a fonte localiza o `Kt` por ele).
- `--no-aead`: pede mídia sem criptografia (só funciona se "Permitir sem criptografia" estiver ligado nos detalhes da tela
  BSP do app). Use se o pacote `cryptography` não estiver instalado.
- Código de saída `0` = recebeu vídeo sem falhas de AEAD.

## Testes

```powershell
cd tests
python -m unittest test_bsp_receiver_sim -v
```

Cobrem HKDF (RFC 5869), HMAC, um vetor cruzado com o código Kotlin, depacotadores H.264/AAC, ADTS, AEAD (adulteração,
repetição, virada de sequência), formato do retorno binário, estatísticas e uma sessão completa contra um "celular"
falso em loopback (inclusive H.264/AAC reais gerados pelo ffmpeg, remontados e decodificados). Os testes que dependem
de `cryptography` ou de `ffmpeg` são pulados se faltarem.
