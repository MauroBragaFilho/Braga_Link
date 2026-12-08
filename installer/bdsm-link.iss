; Instalador do BDSM Link (plugin nativo do OBS Studio) - Inno Setup 6.
;
; Layout recomendado pela documentacao do OBS (obsproject.com/kb/plugins-guide):
;   %PROGRAMDATA%\obs-studio\plugins\<nome>\bin\64bit\<nome>.dll   (o nome da DLL = nome da pasta)
;   %PROGRAMDATA%\obs-studio\plugins\<nome>\data\locale\*.ini
; O local legado (Program Files\obs-studio\obs-plugins\64bit) esta obsoleto e NAO e usado aqui.
; Pastas de plugins que o OBS 28+ (inclusive o 32.x e o 33.x) varre:
;   %PROGRAMDATA%\obs-studio\plugins    PADRAO (administrador) - recomendado pela documentacao
;   (%APPDATA%\obs-studio\plugins NAO e usado: o OBS 32 nao carregou o plugin dali em teste real.)
;
; O instalador faz tudo sozinho:
; - se o OBS (obs64.exe) estiver aberto, pede para fecha-lo antes de copiar a DLL (Repetir / Cancelar);
;   nunca fecha o OBS por conta propria. O desinstalador faz o mesmo;
; - remove a copia antiga em %APPDATA%\obs-studio\plugins\bdsm-link (instalador "somente para mim" de
;   versoes antigas) e a entrada dela em Configuracoes > Aplicativos, para so a do ProgramData existir;
; - a pagina "Pre-requisitos" so AVISA (nunca bloqueia): OBS Studio nao encontrado ou sem o FFmpeg que a
;   fonte BSP usa (avcodec-62.dll, OBS 32.2 ou mais novo). A fonte BSP recebe video e audio do celular
;   sem nenhum outro programa.
;
; Compilar (o CI faz isto):
;   ISCC.exe /DAppVersion=1.0.0 /DSourceDir=..\release\RelWithDebInfo\bdsm-link installer\bdsm-link.iss
;
; ATENCAO: nunca compilado/testado fora do CI (o PC de desenvolvimento nao tem o Inno Setup).

#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\release\RelWithDebInfo\bdsm-link"
#endif

[Setup]
AppId={{9ED79503-86F2-41B1-974B-5C8C3FE3880B}
AppName=BDSM Link para OBS Studio
AppVersion={#AppVersion}
AppVerName=BDSM Link {#AppVersion}
AppPublisher=Braga Digital Studio
; {commonappdata} = C:\ProgramData (local recomendado pela documentacao do OBS)
DefaultDirName={commonappdata}\obs-studio\plugins\bdsm-link
; A pasta TEM de ser ...\plugins\bdsm-link (o OBS procura bin\64bit\<pasta>.dll): sem pagina de pasta.
DisableDirPage=yes
; Sempre o ProgramData: a pasta de uma instalacao antiga em %APPDATA% (registrada em HKCU) nao e reaproveitada.
UsePreviousAppDir=no
DisableProgramGroupPage=yes
PrivilegesRequired=admin
; So instala para todos os usuarios (ProgramData): o OBS 32 nao carregou o plugin a partir de
; %APPDATA%\obs-studio\plugins (testado), entao a opcao "somente para mim" foi removida.
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\release
OutputBaseFilename=bdsm-link-{#AppVersion}-windows-x64-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=BDSM Link para OBS Studio
; O OBS aberto e tratado em PrepareToInstall e InitializeUninstall (pede para o usuario fechar).
CloseApplications=no
; %APPDATA% e tocado de proposito: so para apagar a copia antiga (InstallDelete e RemoveOldPerUserEntry).
UsedUserAreasWarning=no
LicenseFile=..\LICENSE

[Languages]
Name: "brazilianportuguese"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[InstallDelete]
; Migracao: versoes anteriores podiam instalar em %APPDATA% (com o proprio unins000.exe). Apaga a pasta
; inteira para restar so a copia do ProgramData; a entrada antiga em Aplicativos sai em CurStepChanged.
; Roda depois de PrepareToInstall, ou seja, com o OBS ja fechado (a DLL nao esta presa).
Type: filesandordirs; Name: "{userappdata}\obs-studio\plugins\bdsm-link"

[Files]
; Layout identico ao do ZIP do CI: bdsm-link\bin\64bit\bdsm-link.dll e bdsm-link\data\locale\*.ini
Source: "{#SourceDir}\bin\64bit\*"; DestDir: "{app}\bin\64bit"; Excludes: "*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceDir}\data\*"; DestDir: "{app}\data"; Flags: ignoreversion recursesubdirs createallsubdirs

[UninstallDelete]
; O desinstalador (registrado em Configuracoes > Aplicativos) remove os arquivos instalados e a pasta se
; ficar vazia. O token pareado (%APPDATA%\obs-studio\plugin_config\bdsm-link) NAO e apagado.
Type: dirifempty; Name: "{app}"

[Messages]
brazilianportuguese.WelcomeLabel2=Este assistente instalará o [name/ver] no OBS Studio (32.2 ou mais novo, 64 bits).%n%nSe o OBS Studio estiver aberto, o instalador vai pedir para você fechá-lo antes de copiar o plugin.%n%nO vídeo e o áudio do celular chegam pela fonte BSP do próprio plugin: não é preciso instalar mais nada.
english.WelcomeLabel2=This wizard will install [name/ver] for OBS Studio (32.2 or newer, 64-bit).%n%nIf OBS Studio is open, the installer will ask you to close it before copying the plugin.%n%nThe phone video and audio arrive through the plugin's own BSP source: nothing else needs to be installed.
brazilianportuguese.FinishedLabel=O BDSM Link foi instalado. Abra o OBS Studio e use o menu Painéis (Docks) > BDSM Link. Não use ao mesmo tempo o script Python bdsm_link_obs.py (os dois enviam tally).
english.FinishedLabel=BDSM Link was installed. Open OBS Studio and use the Docks menu > BDSM Link. Do not run the Python script bdsm_link_obs.py at the same time (both send tally).

[Code]
const
  // Mesmo AppId de [Setup]: a chave que um instalador antigo "somente para mim" deixou em HKCU.
  OldUninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{9ED79503-86F2-41B1-974B-5C8C3FE3880B}_is1';

var
  PrereqPage: TWizardPage;
  PrereqNeeded: Boolean;

function IsPt: Boolean;
begin
  Result := ActiveLanguage = 'brazilianportuguese';
end;

function Tx(const Pt, En: String): String;
begin
  if IsPt then Result := Pt else Result := En;
end;

// Pasta do OBS Studio (sem barra final), ou '' se nao achar.
function ObsDir: String;
var
  Path: String;
begin
  Result := '';
  // O instalador oficial do OBS grava o caminho em HKLM\SOFTWARE\OBS Studio (valor padrao)
  if RegQueryStringValue(HKLM64, 'SOFTWARE\OBS Studio', '', Path) and DirExists(Path) then
    Result := RemoveBackslashUnlessRoot(Path)
  else if RegQueryStringValue(HKLM32, 'SOFTWARE\OBS Studio', '', Path) and DirExists(Path) then
    Result := RemoveBackslashUnlessRoot(Path)
  else if FileExists(ExpandConstant('{commonpf64}\obs-studio\bin\64bit\obs64.exe')) then
    Result := ExpandConstant('{commonpf64}\obs-studio');
end;

// A fonte BSP decodifica com o FFmpeg do proprio OBS (avcodec-62: OBS 32.2 ou mais novo).
function ObsHasBspFfmpeg(const Dir: String): Boolean;
begin
  Result := FileExists(Dir + '\bin\64bit\avcodec-62.dll');
end;

function IsObsRunning: Boolean;
var
  ResultCode: Integer;
begin
  Result := False;
  if Exec(ExpandConstant('{sys}\cmd.exe'), '/C tasklist /NH /FI "IMAGENAME eq obs64.exe" | find /I "obs64.exe" >nul',
          '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
    Result := (ResultCode = 0);
end;

// Espera o usuario fechar o OBS (Repetir) ou desistir (Cancelar). Nunca fecha o OBS.
// Com /SUPPRESSMSGBOXES a resposta padrao e Cancelar: nada e copiado com a DLL presa.
function WaitForObsClosed(const Pt, En: String): Boolean;
begin
  Result := True;
  while IsObsRunning do
  begin
    if SuppressibleMsgBox(Tx(Pt, En), mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY then
    begin
      Result := False;
      Exit;
    end;
  end;
end;

function BuildPrereqText: String;
var
  Txt, Dir: String;
begin
  Txt := '';
  PrereqNeeded := False;

  if IsObsRunning then
  begin
    PrereqNeeded := True;
    Txt := Txt + Tx('[ATENÇÃO] O OBS Studio está ABERTO. Feche-o agora; antes de copiar o plugin o instalador confere de novo e espera ele ser fechado.',
                    '[WARNING] OBS Studio is OPEN. Close it now; before copying the plugin the installer checks again and waits for it to be closed.') + #13#10#13#10;
  end;

  Dir := ObsDir;
  if Dir = '' then
  begin
    PrereqNeeded := True;
    Txt := Txt + Tx('[FALTA] O OBS Studio não foi encontrado (registro/pasta padrão). O plugin exige o OBS Studio 32.2 ou mais novo (64 bits): https://obsproject.com/download',
                    '[MISSING] OBS Studio was not found (registry/default folder). The plugin requires OBS Studio 32.2 or newer (64-bit): https://obsproject.com/download') + #13#10#13#10;
  end
  else if not ObsHasBspFfmpeg(Dir) then
  begin
    PrereqNeeded := True;
    Txt := Txt + Tx('[ATUALIZE] O OBS Studio encontrado não tem o FFmpeg que a fonte BSP usa (avcodec-62.dll). Atualize para o OBS Studio 32.2 ou mais novo: https://obsproject.com/download',
                    '[UPDATE] The OBS Studio found does not have the FFmpeg the BSP source uses (avcodec-62.dll). Update to OBS Studio 32.2 or newer: https://obsproject.com/download') + #13#10#13#10;
  end;

  Txt := Txt + Tx('Esta verificação NÃO bloqueia a instalação: você pode continuar e resolver o que falta depois.',
                  'This check does NOT block the installation: you can continue and fix what is missing later.');
  Result := Txt;
end;

procedure InitializeWizard;
var
  Memo: TNewMemo;
begin
  PrereqPage := CreateCustomPage(wpWelcome,
    Tx('Pré-requisitos', 'Prerequisites'),
    Tx('Verificação do OBS Studio (apenas informativa).',
       'OBS Studio check (informational only).'));
  Memo := TNewMemo.Create(PrereqPage);
  Memo.Parent := PrereqPage.Surface;
  Memo.Left := 0;
  Memo.Top := 0;
  Memo.Width := PrereqPage.SurfaceWidth;
  Memo.Height := PrereqPage.SurfaceHeight;
  Memo.ReadOnly := True;
  Memo.ScrollBars := ssVertical;
  Memo.WordWrap := True;
  Memo.Text := BuildPrereqText; // tambem define PrereqNeeded
end;

// Pagina so aparece se algo faltar ou o OBS estiver aberto.
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := False;
  if (PrereqPage <> nil) and (PageID = PrereqPage.ID) then
    Result := not PrereqNeeded;
end;

// Antes de copiar qualquer arquivo: com o OBS aberto a DLL esta presa e nao pode ser substituida.
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not WaitForObsClosed(
    'O OBS Studio está aberto e a DLL do plugin não pode ser substituída com ele em uso.' + #13#10#13#10 +
    'Feche o OBS Studio e clique em Repetir (ou em Cancelar para sair sem instalar).',
    'OBS Studio is open and the plugin DLL cannot be replaced while it is running.' + #13#10#13#10 +
    'Close OBS Studio and click Retry (or Cancel to quit without installing).') then
    Result := Tx('Instalação cancelada: o OBS Studio continua aberto. Feche-o e rode o instalador de novo.',
                 'Installation cancelled: OBS Studio is still open. Close it and run the installer again.');
end;

// A entrada "BDSM Link" que um instalador antigo "somente para mim" deixou em Aplicativos aponta para a
// pasta de %APPDATA% que o [InstallDelete] apagou: sai junto (so se apontar mesmo para la).
procedure RemoveOldPerUserEntry;
var
  Location, UserDir: String;
begin
  if not RegQueryStringValue(HKCU, OldUninstallKey, 'InstallLocation', Location) then Exit;
  UserDir := Lowercase(AddBackslash(ExpandConstant('{userappdata}\obs-studio\plugins\bdsm-link')));
  if Pos(UserDir, Lowercase(AddBackslash(Location))) = 1 then
  begin
    if RegDeleteKeyIncludingSubkeys(HKCU, OldUninstallKey) then
      Log('Entrada antiga removida: HKCU\' + OldUninstallKey)
    else
      Log('Nao foi possivel remover a entrada antiga: HKCU\' + OldUninstallKey);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
    RemoveOldPerUserEntry;
end;

// O desinstalador tambem nao apaga a DLL com o OBS aberto.
function InitializeUninstall: Boolean;
begin
  Result := WaitForObsClosed(
    'O OBS Studio está aberto e a DLL do plugin não pode ser removida com ele em uso.' + #13#10#13#10 +
    'Feche o OBS Studio e clique em Repetir (ou em Cancelar para não desinstalar agora).',
    'OBS Studio is open and the plugin DLL cannot be removed while it is running.' + #13#10#13#10 +
    'Close OBS Studio and click Retry (or Cancel to not uninstall now).');
end;
