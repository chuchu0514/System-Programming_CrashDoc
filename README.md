# CrashDoc — 원격 크래시 분석 시스템

ELEC462 System Programming, Team 23 (김경민, 최완호, 추진성)

CrashDoc은 사용자 프로그램을 대신 실행하다가 비정상 종료하면, 커널이 알려주는 종료 정보(시그널, 종료 코드)와
실행 시간·최대 메모리·마지막 출력·소스 코드를 모아 TCP로 분석 서버에 보내고,
서버가 돌려준 **원인 추정과 점검 포인트**를 바로 보여줍니다.
컴파일 에러 설명, 크래시 기록 조회, 서버 실시간 대시보드도 제공합니다.

---

## 1. 주요 기능

| 기능 | 명령 | 하는 일 | 핵심 기법 |
| --- | --- | --- | --- |
| 감시 실행 + 크래시 분석 | `crashdoc run` | 프로그램을 가상 터미널에서 실행하고, 비정상 종료하면 서버에 분석 요청 | `forkpty`, `execvp`, `wait4`, `poll`, 원형 큐 |
| 멈춤 감지 | `crashdoc run --timeout 초` | 제한 시간(기본 10초)을 넘기면 프로그램을 강제 종료하고 "시간 초과"로 분석 | `clock_gettime`, `kill(SIGKILL)`, `wait4` |
| 컴파일 에러 설명 | `crashdoc build` | gcc를 대신 실행해 첫 번째 에러를 서버에 보내 설명을 받음 | `fork`, `pipe`, `dup2`, `execvp` |
| 기록 목록 | `crashdoc history` | 서버에 저장된 최근 크래시 목록 | 파일 I/O, `mkdir` |
| 기록 상세 | `crashdoc show` | 기록 하나의 실행 정보와 분석 결과 | 파일 I/O |
| LLM 분석 + 자동 전환 | (서버) | 로컬 LLM(ollama)으로 분석, 실패하거나 느리면 규칙 기반으로 자동 전환 | `fork` + `execvp`(curl), `pipe`, `poll`, `kill` |
| 실시간 대시보드 | (서버) | 요청 수(종류별), 시그널별 크래시 수, 최근 크래시 5개를 1초마다 갱신 | `pthread`, `mutex`, ncurses |
| 동시 접속 서버 | (서버) | 연결마다 작업 스레드 하나, 공유 통계는 mutex로 보호 | `socket`/`bind`/`listen`/`accept`, `pthread_create` |
| 안전 종료 | (서버) | Ctrl+C, 창 닫기, `kill`에도 로그를 남기고 터미널을 복구한 뒤 종료 | `sigaction`, `pthread_sigmask`, `pthread_join` |

---

## 2. 요구 환경

- Ubuntu 24.04 (WSL 포함), gcc, make
- 서버 대시보드용 ncurses 개발 패키지

```bash
sudo apt install build-essential libncurses-dev
```

- (선택) LLM 분석을 쓰려면 서버 컴퓨터에 `curl`과 [ollama](https://ollama.com) + `qwen3.5:9b` 모델 (약 6.6GB, 메모리 8GB 이상 여유 권장)

```bash
curl -fsSL https://ollama.com/install.sh | sh
ollama pull qwen3.5:9b
```

ollama가 없어도 서버는 규칙 기반 분석으로 정상 동작합니다.

**LLM 워밍업**: 첫 요청은 모델을 메모리(GPU)에 올리느라 1분 이상 걸릴 수 있고, 그다음부터는 수 초 안에 답합니다(NVIDIA GPU 기준 약 1~2초).
ollama는 마지막 요청 후 5분이 지나면 모델을 내리므로, 시연 전에는 `crashdoc run tests/segv`를 한 번 실행해 두세요.
더 오래 유지하려면 `sudo systemctl edit ollama`에 아래를 넣고 `sudo systemctl restart ollama` 하세요.

```
[Service]
Environment="OLLAMA_KEEP_ALIVE=1h"
```

---

## 3. 빌드

```bash
make              # crashdoc(클라이언트) + crashdoc-server(서버)
make crashdoc     # 클라이언트만 (서버를 켜지 않는 컴퓨터)
make tests        # tests/ 의 크래시 테스트 프로그램
make clean
```

---

## 4. 빠른 시작 (한 컴퓨터에서)

```bash
# 터미널 1: 서버 (창 높이 20줄 이상 권장)
./crashdoc-server 9000 --no-llm

# 터미널 2: 클라이언트
./crashdoc run tests/segv
./crashdoc history
./crashdoc show 1
```

---

## 5. 클라이언트 사용법 (`crashdoc`)

```
crashdoc run     [--timeout 초] [--server 호스트:포트] <프로그램> [인자...]
crashdoc build   [--server 호스트:포트] gcc [인자...]
crashdoc history [--server 호스트:포트] [-n 개수]
crashdoc show    [--server 호스트:포트] <번호>
```

**서버 주소**는 다음 순서로 정해집니다.

1. `--server 호스트:포트` 옵션
2. 환경변수 `CRASHDOC_SERVER` (예: `export CRASHDOC_SERVER=192.168.0.228:9000`)
3. 기본값 `127.0.0.1:9000`

### run — 감시 실행

```bash
./crashdoc run tests/segv
./crashdoc run ./myprog arg1 arg2
./crashdoc run --timeout 3 tests/loop     # 3초가 넘으면 강제 종료
```

- `--timeout 초`: 실행 제한 시간. 기본 10초, `0`이면 제한 없음. 제한을 넘기면 CrashDoc이 프로그램을 `SIGKILL`로 종료하고 "실행 시간 제한 초과"로 서버에 분석을 요청합니다.
- 옵션은 프로그램 이름 **앞**에만 씁니다. 프로그램 이름 뒤의 인자는 모두 그 프로그램에 그대로 전달됩니다.

- 프로그램의 출력은 그대로 화면에 보이고, 키보드 입력도 프로그램에 그대로 전달됩니다.
- 정상 종료(종료 코드 0)하면 서버에 아무것도 보내지 않습니다.
- 시그널로 죽거나 종료 코드가 0이 아니면 다음을 출력합니다.
  - 수집한 사실: 종료 원인, 실행 시간, 최대 메모리
  - 서버의 분석: 오류 유형, 원인 추정, 점검 포인트, 마지막 출력(최대 10줄)
- 실행 파일 옆에 같은 이름의 `.c` 파일이 있으면(예: `tests/segv` ↔ `tests/segv.c`) 소스도 함께 보내 LLM이 줄 번호까지 짚을 수 있습니다.
- `crashdoc`의 종료 코드는 프로그램의 종료 코드를 따릅니다(시그널로 죽으면 128 + 시그널 번호).
- 서버에 연결할 수 없으면 수집한 사실만 출력하고 "서버에 연결할 수 없어 분석을 생략합니다"를 표시합니다.

### build — 컴파일 에러 설명

```bash
./crashdoc build gcc main.c -o main
./crashdoc build gcc -DCRASHDOC_TEST_BUILD_ERROR tests/build_err.c -o /tmp/x
```

- gcc의 출력은 그대로 화면에 보입니다.
- 컴파일이 실패하면 첫 번째 에러와 소스를 서버로 보내 설명을 받습니다.
- 규칙으로 분류하는 에러: 세미콜론 누락, 선언되지 않은 이름, 함수 선언 누락(implicit declaration), 포인터 자료형 불일치, 링크 에러(`undefined reference`). 그 밖의 에러는 LLM이 설명합니다.
- gcc는 세미콜론이 빠진 줄이 아니라 **그 다음 줄**을 가리키므로, 표시된 줄의 바로 앞 문장을 확인하세요.
- 함수 선언 누락과 포인터 자료형 불일치는 gcc 13(Ubuntu 24.04)에서는 경고라 컴파일이 성공하고, gcc 14 이상에서는 에러로 처리됩니다.

### history / show — 기록 조회

```bash
./crashdoc history          # 최근 10개
./crashdoc history -n 3     # 최근 3개
./crashdoc show 12          # 12번 기록 자세히
```

없는 번호를 주면 "해당 번호의 기록을 찾지 못했습니다"를 표시합니다.

---

## 6. 서버 사용법 (`crashdoc-server`)

```
crashdoc-server <포트> [--no-llm]
```

| 옵션 | 설명 |
| --- | --- |
| `<포트>` | 손님을 받을 TCP 포트 (예: 9000) |
| `--no-llm` | LLM을 끄고 규칙 기반 분석만 사용 (LLM이 없는 컴퓨터, 비상용) |

- 기본은 **LLM 먼저 시도 → 실패하거나 180초가 넘으면 규칙 기반**입니다. 클라이언트는 서버 응답을 최대 190초 기다립니다.
- 서버 화면은 대시보드만 사용합니다. 화면에 다른 출력을 하지 않습니다.

### 대시보드

```
CrashDoc server  port=9000  llm=off

total   : 7
active  : 0
errors  : 0
requests: run 5  build 1  history 1  show 0

crashes by signal
  no-signal ( 0) : 1
  SIGABRT   ( 6) : 1
  SIGFPE    ( 8) : 1
  SIGSEGV   (11) : 4

recent crashes
  16:04:15  127.0.0.1        tests/segv            SIGSEGV
  16:04:12  127.0.0.1        tests/loop            TIMEOUT
```

- `total`: 처리가 끝난 요청 수 / `active`: 지금 처리 중 / `errors`: 에러로 답한 수
- `requests`: 요청 종류별 수 (`run`, `build`, `history`, `show`)
- `crashes by signal`, `recent crashes`: `run`으로 들어온 크래시만 기록합니다. 시간 초과는 `TIMEOUT`으로 표시됩니다.
- 창 크기는 서버를 켤 때 정해지므로, **창을 20줄 이상으로 키운 뒤 켜 주세요.**

### 로그와 기록 파일

| 파일 | 내용 |
| --- | --- |
| `logs/server.log` | 서버 시작·종료, 접속, 요청별 처리 결과 (`tail -f logs/server.log`로 실시간 확인) |
| `data/crash_records.bin` | 크래시 기록 (`history`, `show`가 읽음) |

두 폴더 모두 서버를 실행한 폴더에 자동으로 만들어지며, git에는 올라가지 않습니다.

### 종료

`Ctrl+C`, 터미널 창 닫기, `kill`(SIGTERM) 모두 같은 방식으로 정리합니다.
새 연결을 그만 받고 → 처리 중인 요청을 최대 3초 기다린 뒤 → 대시보드 화면을 원래 터미널로 복구하고 → 로그에 `서버 종료`를 남깁니다.

---

## 7. 다른 컴퓨터에서 접속하기

같은 공유기(같은 와이파이)에 있는 컴퓨터끼리 접속하는 방법입니다.

### 서버가 일반 리눅스(우분투)일 때

```bash
sudo ufw allow 9000/tcp     # 방화벽을 쓰는 경우
hostname -I                 # 이 주소로 접속
```

### 서버가 WSL일 때 — Windows 11

`C:\Users\<사용자>\.wslconfig` 파일에 아래를 적고 `wsl --shutdown` 후 WSL을 다시 켭니다.

```
[wsl2]
networkingMode=mirrored
```

관리자 PowerShell에서 방화벽을 엽니다.

```powershell
New-NetFirewallRule -DisplayName "CrashDoc 9000" -Direction Inbound -Protocol TCP -LocalPort 9000 -Action Allow
Set-NetFirewallHyperVVMSetting -Name '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -DefaultInboundAction Allow
```

### 서버가 WSL일 때 — Windows 10 (포트 포워딩)

WSL에서 주소를 확인합니다.

```bash
hostname -I        # 예: 172.22.117.154
```

관리자 PowerShell에서 윈도우 9000번 → WSL 9000번으로 넘겨주고 방화벽을 엽니다.

```powershell
netsh interface portproxy add v4tov4 listenaddress=0.0.0.0 listenport=9000 connectaddress=172.22.117.154 connectport=9000
New-NetFirewallRule -DisplayName "CrashDoc 9000" -Direction Inbound -Protocol TCP -LocalPort 9000 -Action Allow
ipconfig           # 이더넷/Wi-Fi의 IPv4 주소(192.168.x.x)로 접속
```

- WSL 주소는 재부팅하면 바뀔 수 있습니다. 바뀌면 `portproxy`를 다시 등록하세요.
- 이 방식에서는 대시보드의 IP가 클라이언트 주소 대신 윈도우가 넘겨준 주소(예: `172.22.112.1`)로 보입니다.
- 설정 확인: `netsh interface portproxy show all` / 지우기: `netsh interface portproxy delete v4tov4 listenaddress=0.0.0.0 listenport=9000`

### 클라이언트 컴퓨터에서 확인

```bash
nc -vz 192.168.0.228 9000                       # succeeded!가 나와야 합니다
./crashdoc run --server 192.168.0.228:9000 tests/segv
```

---

## 8. 테스트 프로그램 (`tests/`)

`make tests`로 빌드합니다.

| 파일 | 내용 | 기대 결과 |
| --- | --- | --- |
| `segv.c` | 두 줄 출력 후 NULL 역참조 | SIGSEGV(11), 마지막 출력 2줄 |
| `fpe.c` | 0으로 나누기 | SIGFPE(8) |
| `abort.c` | 같은 메모리를 두 번 `free` | SIGABRT(6), glibc의 `double free` 메시지 |
| `exit3.c` | `return 3` | 시그널 없이 종료 코드 3 |
| `many.c` | 15줄 출력 후 SIGSEGV | 마지막 출력에 06~15번 줄(10줄)만 남음 |
| `noout.c` | 출력 없이 SIGSEGV | 마지막 출력 "(출력 정보 없음)" |
| `loop.c` | 무한 루프 | 기본 10초(`--timeout`으로 변경) 뒤 강제 종료, "실행 시간 제한 초과"로 분석 |
| `build_err.c` | `-DCRASHDOC_TEST_BUILD_ERROR`를 주면 선언 안 한 변수 사용 | `crashdoc build`에서 컴파일 에러 설명 |
| `test_analyzer.c` | 분석기만 서버 없이 단독 실행하는 테스트 | — |

---

## 9. 동작 흐름 (`crashdoc run tests/segv` 한 번)

| 순서 | 누가 | 무엇을 |
| --- | --- | --- |
| 1 | 클라이언트 | `forkpty`로 가상 터미널을 붙인 자식 생성 → 자식이 `execvp`로 `tests/segv` 실행 |
| 2 | 클라이언트 | `poll`로 자식 출력과 키보드를 동시에 감시, 출력은 화면에 쓰고 마지막 10줄은 원형 큐에 저장 |
| 3 | 자식 | NULL 역참조 → 커널이 SIGSEGV로 종료 |
| 4 | 클라이언트 | `wait4`로 시그널 번호와 최대 메모리 수집, 실행 시간 계산, `segv.c` 읽기 |
| 5 | 클라이언트 | `connect` → ANALYZE 메시지 전송 |
| 6 | 서버 main | `accept` → 연결마다 `pthread_create`로 작업 스레드 |
| 7 | 서버 작업 스레드 | 메시지 해석 → 통계 갱신(mutex) → 분석기 호출 |
| 8 | 분석기 | `fork` + `execvp`로 curl 실행 → ollama에 질문, `pipe`로 답 수신 (실패하거나 시간이 넘으면 규칙 기반) |
| 9 | 서버 작업 스레드 | 기록 저장(mutex) → RESULT 전송 → 연결 종료 |
| 10 | 대시보드 스레드 | 1초 뒤 통계 복사본을 받아 화면 갱신 |
| 11 | 클라이언트 | 수집한 사실 + 서버 분석 출력 |

---

## 10. 통신 규칙

모든 메시지는 `[길이 4바이트(네트워크 바이트 순서)][종류 1바이트][본문]` 형식입니다.
TCP는 메시지 경계가 없으므로 `send_msg` / `recv_msg`가 길이만큼 끝까지 보내고 받습니다.
연결 하나에 요청 하나, 응답 하나입니다.

| 종류 | 방향 | 본문 |
| --- | --- | --- |
| `ANALYZE` (1) | 클라 → 서버 | `키=값` 줄들 + 빈 줄 + 소스 코드 + 마지막 출력 |
| `BUILD` (2) | 클라 → 서버 | gcc 에러 텍스트 (+ 소스) |
| `HISTORY` (3) | 클라 → 서버 | `n=10` |
| `SHOW` (4) | 클라 → 서버 | `id=12` |
| `RESULT` (10) | 서버 → 클라 | 화면에 그대로 출력할 텍스트 |
| `ERROR` (11) | 서버 → 클라 | 에러 사유 한 줄 |

---

## 11. 사용한 시스템 콜과 기법

| 분류 | 사용한 곳 | 주요 함수 |
| --- | --- | --- |
| Process | 감시 실행, gcc 실행, curl 실행 | `fork`, `forkpty`, `execvp`, `waitpid`, `wait4`, `_exit` |
| Pipe | gcc 에러 가로채기, curl 응답 받기 | `pipe`, `dup2` |
| Signal | 크래시 판별, SIGPIPE 무시, 안전 종료, 시간 초과 시 강제 종료 | `sigaction`, `signal`, `kill`, `pthread_sigmask` |
| Terminal | 가상 터미널, raw 모드와 복구, 서버 대시보드 | `tcgetattr`, `tcsetattr`, `ioctl`, ncurses |
| Socket | 클라이언트 ↔ 서버 통신 | `socket`, `bind`, `listen`, `accept`, `connect`, `setsockopt`, `getaddrinfo` |
| Thread | 연결마다 작업 스레드, 대시보드 스레드 | `pthread_create`, `pthread_detach`, `pthread_join`, `pthread_mutex_lock` |
| File I/O | 로그, 크래시 기록, 소스 읽기 | `open`, `read`, `write`, `close`, `fopen`, `mkdir` |
| Timer | 실행 시간, 멈춤 감지, 응답 대기 제한 | `clock_gettime`, `poll` 타임아웃, `SO_RCVTIMEO` |

---

## 12. 폴더 구조와 담당

| 폴더 | 내용 | 담당 |
| --- | --- | --- |
| `common/` | 메시지 송수신, 크래시 정보 구조체 변환 | 추진성 |
| `client/` | `crashdoc` 클라이언트 (run, build, history, show) | 최완호 |
| `server/` | 서버 코어(소켓, 스레드, 통계, 로그, 대시보드, 안전 종료) | 추진성 |
| `server/analyzer/` | 분석기 (규칙 기반 + LLM) | 김경민 |
| `server/store/` | 크래시 기록 저장·조회 | 김경민 |
| `tests/` | 일부러 죽는 테스트 프로그램 | 최완호 |

---

## 13. 알려진 제한

- `run` 중 키보드 입력은 자식 프로그램에 전달되고 가상 터미널이 에코하므로, 입력한 글자가 "마지막 출력"에 함께 기록될 수 있습니다. 명령어 여러 줄을 한 번에 붙여넣지 마세요.
- LLM 분석은 서버 컴퓨터 성능에 따라 수십 초 이상 걸릴 수 있습니다. 빠른 확인이 필요하면 `--no-llm`으로 서버를 켜세요.
- 대시보드는 켤 때의 창 크기로 그립니다. 창을 줄이면 아래쪽 내용이 잘립니다.