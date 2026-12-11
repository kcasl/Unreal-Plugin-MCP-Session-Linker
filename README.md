# Claude Session Linker (Unreal Engine 5.8)

C++ 풀빌드 때문에 에디터를 닫아도 **에디터 내부 Terminal의 Claude Code 세션이 끊기지 않게** 하는 에디터 플러그인입니다.

## 동작 원리

Claude Code(2.1.x)의 **백그라운드 세션**(`claude --bg`)을 사용합니다.

```
 [Unreal Editor]                          [에디터 밖: Claude 백그라운드 서비스]
  Terminal 탭 ── claude attach <id> ───▶  claude 세션 (대화, 도구 실행, 컨텍스트)
      ▲  에디터 종료 → attach 클라이언트만 죽음         │ 계속 실행됨 (빌드도 직접 돌릴 수 있음)
      └── 에디터 재시작 → 플러그인이 자동으로 다시 attach ◀┘
```

- 세션 본체는 에디터 프로세스 밖에서 돕니다. 에디터가 닫히면 Terminal 안의 `claude attach` 클라이언트만 종료됩니다.
- 에디터가 다시 켜지면 플러그인이 Terminal 탭을 열고(또는 레이아웃에서 복원된 탭을 써서) 같은 세션에 다시 attach합니다.
- 세션이 멈춰 있으면(PC 재부팅 등) `claude --bg --resume <session-id>`로 **같은 ID, 같은 대화 기록**으로 되살린 뒤 attach합니다.
- 연결된 세션 ID는 `<Project>/Saved/ClaudeSessionLinker/session.json`에 저장됩니다.

## 필요한 것

- Windows, Unreal Engine 5.8 (C++ 프로젝트)
- Visual Studio (프로젝트를 빌드할 수 있는 상태)
- Claude Code CLI(`claude`)가 PATH에 있을 것. 백그라운드 세션(`claude --bg`)을 지원하는 버전이어야 합니다(2.1.345에서 확인). 버전은 `claude --version`으로 확인합니다.

## 사용 설명

### 1단계: 처음 한 번만 하는 설정

1. **플러그인 복사:** `ClaudeSessionLinker/` 폴더를 프로젝트의 `Plugins/` 아래에 복사합니다.
   ```
   MyGame/
   ├─ MyGame.uproject
   ├─ Source/
   └─ Plugins/
      └─ ClaudeSessionLinker/   ← 여기
   ```
2. **빌드:** 에디터를 끈 상태에서 프로젝트를 빌드합니다. `.uproject`를 더블클릭하면 "모듈을 다시 빌드할까요?"가 나오는데, **예**를 누르면 됩니다. Visual Studio에서 `MyGameEditor`를 빌드해도 됩니다.
3. **플러그인 활성화:** 에디터에서 **Edit > Plugins**를 열고 `Claude Session Linker`를 검색해 체크한 뒤 에디터를 재시작합니다. 엔진의 **Terminal** 플러그인(Experimental)은 의존성이라 자동으로 함께 켜집니다.
4. **폴더 신뢰:** 프로젝트 폴더를 Claude Code에서 처음 쓴다면 일반 터미널에서 신뢰 확인을 한 번 수락합니다.
   ```powershell
   cd D:\Path\To\MyGame
   claude        # 신뢰 확인 창에서 수락한 뒤 /exit
   ```
   백그라운드 세션은 신뢰된 폴더에서만 시작됩니다.
5. **MCP 서버 설정:** 아직 하지 않았다면 에디터 콘솔에서 `ModelContextProtocol.GenerateClientConfig ClaudeCode`를 실행합니다. 프로젝트 루트에 `.mcp.json`이 생기고, Claude 세션이 이 파일을 읽어 Unreal MCP 서버에 연결합니다.

### 2단계: 평소 사용

1. **에디터 켜기:** 에디터가 뜨면 Terminal 탭이 열리고 Claude 세션이 자동으로 붙습니다.
   - 처음이면 `UE-<프로젝트명>`이라는 새 백그라운드 세션이 만들어집니다.
   - 이전에 쓰던 세션이 있으면 그 세션에 다시 붙습니다.

   Terminal에는 다음처럼 표시됩니다.
   ```
   [ClaudeLink] Re-attaching to running session f5d93251 (UE-MyGame).
   [ClaudeLink] Attaching to f5d93251. Ctrl+Z detaches; the session keeps running outside the editor.
   ```
2. **평소처럼 작업:** Terminal 안의 Claude와 평소처럼 대화하며 작업합니다.
3. **C++ 수정 후 풀빌드가 필요할 때:** 두 가지 방법이 있습니다.
   - **A. Claude에게 맡기기 (권장):** "풀빌드하고 에디터 재시작해줘"라고 말합니다. Claude가 `RebuildAndRestart.ps1`을 실행합니다(아래 "리빌드 스크립트" 참고).
   - **B. 직접 하기:** **Tools > Claude Session Linker > Rebuild & Restart Editor**를 누릅니다. 에디터가 닫히고 별도 콘솔 창에서 빌드가 진행됩니다. 성공하면 에디터가 다시 열립니다.
4. **저장 확인 창 처리:** 에디터가 닫힐 때 저장하지 않은 에셋이 있으면 저장 확인 창이 뜹니다. 직접 저장하거나 취소하세요. 취소하면 빌드도 하지 않습니다.
5. **재시작 후:** 에디터가 다시 뜨면 Terminal이 같은 세션에 자동으로 붙습니다. 대화 기록과 진행 중이던 작업이 그대로 이어집니다.
6. **직접 껐다 켜도 됩니다:** 에디터를 그냥 닫았다가 나중에 다시 켜도 같은 세션에 다시 붙습니다. 그사이 PC를 재부팅해도 대화 기록에서 세션을 되살립니다.

### 3단계: 자주 쓰는 조작

| 하고 싶은 것 | 방법 |
|---|---|
| Terminal 탭을 실수로 닫았을 때 다시 붙이기 | Tools > Claude Session Linker > **Attach Claude Session** |
| 완전히 새 대화로 시작하기 | Tools > Claude Session Linker > **Start New Claude Session** |
| 세션은 두고 Terminal에서 셸만 쓰기 | Terminal에서 `Ctrl+Z` (다시 붙이려면 `claude attach <id>`) |
| 에디터 밖(일반 터미널)에서 같은 세션 보기 | 프로젝트 폴더에서 `claude attach UE-MyGame` |
| 실행 중인 세션 목록 보기 | `claude agents` |
| 안 쓰는 세션 정리하기 | `claude stop <id>` 후 `claude rm <id>` |

## 기능 상세

### 리빌드 스크립트

새 세션에는 리빌드 방법이 시스템 프롬프트에 추가되어 있어서, Claude가 C++ 수정 후 직접 실행할 수 있습니다:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "<Plugin>/Resources/Scripts/RebuildAndRestart.ps1" -ProjectFile "<Project>.uproject"
```

1. 플러그인에 에디터 종료를 요청합니다. 저장 확인 창은 사용자가 처리합니다.
2. 에디터 종료를 기다립니다. 이때 Claude 세션은 계속 살아서 이 스크립트를 기다립니다.
3. `Build.bat <Project>Editor Win64 Development`를 실행하고 에러만 추려서 출력합니다. 전체 로그는 `Saved/ClaudeSessionLinker/LastBuild.log`에 남습니다.
4. 빌드에 성공하면 에디터를 다시 실행합니다. 에디터가 켜지면 Terminal이 같은 세션에 자동으로 다시 붙습니다.
   빌드에 실패하면 에디터를 실행하지 않습니다. Claude가 에러를 보고 고친 뒤 `-NoClose`를 붙여 다시 실행합니다.

### 메뉴 / 콘솔 명령

| 메뉴 (Tools > Claude Session Linker) | 콘솔 명령 | 설명 |
|---|---|---|
| Attach Claude Session | `ClaudeLink.Attach` | 새 Terminal 탭을 열어 세션에 attach |
| Start New Claude Session | `ClaudeLink.NewSession` | 연결을 끊고 새 백그라운드 세션 시작 |
| Rebuild & Restart Editor | `ClaudeLink.RebuildAndRestart` | 에디터 종료 → 별도 콘솔 창에서 빌드 → 성공 시 재실행 (실패하면 그 창에서 Claude 세션에 attach) |
| — | `ClaudeLink.Forget` | 저장된 세션 연결만 삭제 |

Terminal 안에서 `Ctrl+Z`를 누르면 attach에서 빠져나와 셸로 돌아갑니다. 세션은 계속 돌아갑니다.

## 설정 (Editor Preferences > Plugins > Claude Session Linker)

| 항목 | 기본값 | 설명 |
|---|---|---|
| Auto Attach On Startup | on | 에디터 시작 시 자동 attach |
| Session Name | `UE-<Project>` | 새 백그라운드 세션 이름 |
| Extra Claude Arguments | (빈 값) | 새 세션 생성 시 추가 인자 (예: `--permission-mode acceptEdits`) |
| Skip Terminal Activity Prompt On Linker Close | on | 플러그인이 에디터를 닫을 때 Terminal 플러그인의 "출력 중인 터미널이 있습니다" 확인을 이번 종료에 한해 건너뜀 |
| Accept Close Requests From Script | on | `RebuildAndRestart.ps1`의 종료 요청 허용 |
| Editor Target Override | (자동) | 빌드할 에디터 타깃. 비우면 `Source/*Editor.Target.cs`에서 찾음 |
| Build Configuration | Development | 빌드 구성 |

## 알아둘 점

- 에디터가 꺼져 있는 동안에는 Unreal MCP 도구를 쓸 수 없습니다. 재시작 후에도 MCP 도구 호출이 실패하면 Claude 프롬프트에서 `/mcp`로 서버를 다시 연결하세요.
- 에디터를 닫는 순간 Claude가 응답을 출력하던 중이었다면 그 화면 출력만 끊깁니다. 세션은 백그라운드에서 그 작업을 계속합니다.
- 이 플러그인을 쓰기 전에 Terminal에서 그냥 `claude`로 띄운 세션은 백그라운드 세션이 아닙니다. 그 대화를 이어가려면 그 세션을 종료한 뒤 `claude --bg --resume <id>`로 백그라운드 세션으로 옮기세요.

## 문제 해결

| 증상 | 원인 / 해결 |
|---|---|
| Terminal에 `This folder is not trusted by Claude Code yet` | 1단계의 4번(폴더 신뢰)을 한 뒤 **Attach Claude Session**을 누릅니다. |
| Terminal에 `The claude CLI is not on PATH` | Claude Code를 설치하거나 PATH를 확인합니다. 에디터는 실행될 때의 PATH를 쓰므로, PATH를 바꿨다면 에디터를 재시작합니다. |
| 에디터를 켜도 Terminal 탭이 안 열림 | Output Log에서 `LogClaudeSessionLinker`를 확인합니다. Editor Preferences의 `Auto Attach On Startup`이 켜져 있는지도 확인하고, 수동으로 **Attach Claude Session**을 누릅니다. |
| Terminal 탭이 두 개 열림 | 레이아웃에서 복원된 Terminal 탭이 뒤쪽에 숨어 있어 아직 시작되지 않았을 때 생깁니다. 남는 탭은 닫으면 됩니다. |
| 리빌드 스크립트가 `The editor did not close` (exit 2) | 저장 확인 창에서 취소했거나 10분 안에 닫히지 않은 경우입니다. 에디터를 직접 닫고 `-NoClose`를 붙여 다시 실행합니다. |
| 빌드 실패 (exit 1) | 에러는 스크립트 출력에, 전체 로그는 `Saved/ClaudeSessionLinker/LastBuild.log`에 있습니다. 고친 뒤 `-NoClose`를 붙여 다시 실행합니다. |
| 재시작 후 Unreal MCP 도구가 실패 | Claude 프롬프트에서 `/mcp`로 서버를 다시 연결합니다. |
| 엉뚱한 세션에 붙음 | **Start New Claude Session**을 누르거나, `Saved/ClaudeSessionLinker/session.json`을 지우고 다시 attach합니다. |

## 파일 구성

```
ClaudeSessionLinker/
├─ ClaudeSessionLinker.uplugin
├─ Config/FilterPlugin.ini
├─ Resources/Scripts/
│  ├─ ClaudeLink.ps1            # attach / revive / create
│  ├─ RebuildAndRestart.ps1     # close editor → build → relaunch
│  └─ Common.ps1                # 두 스크립트가 공유하는 헬퍼
└─ Source/ClaudeSessionLinker/
   ├─ ClaudeSessionLinker.Build.cs
   ├─ Public/ClaudeSessionLinkerSettings.h
   └─ Private/
      ├─ ClaudeSessionLinkerModule.cpp      # 모듈: 메뉴, 콘솔 명령, 연결
      ├─ ClaudeTerminalAttacher.h/.cpp      # Terminal 탭 찾기/열기 + attach 명령 입력
      ├─ ClaudeEditorRestarter.h/.cpp       # 에디터 종료 흐름, 종료 요청 감시, 리빌드 스크립트 실행
      └─ ClaudeSessionLinkerUtils.h/.cpp    # 경로, 상태 파일 이름, 설정 기본값
```

런타임 상태 파일은 `<Project>/Saved/ClaudeSessionLinker/` 아래에 생깁니다: `session.json`, `editor.json`, `close_request.json`, `LastBuild.log`, `last_build.json`.
