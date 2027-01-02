# Proxima OS V2

연산 말고는 아무것도 하지 않는 x86-64 운영체제. 직접 만든 UEFI 부트로더와 C 커널로 돌고,
코어 하나하나를 끝까지 쓰는 것을 목표로 한다. 설계는
[Rabbit Hop Architecture (RHA)](docs/RABBIT_HOP.md)를 따른다.

```
Application → Rabbit Gate (권한 검증) → Target Module → Hardware
```

## 무엇이 들어 있나

| 부분 | 내용 |
|---|---|
| 부팅 | 직접 만든 UEFI 부트로더 (Limine 프로토콜 일부), RAM 4GB 넘는 컴퓨터 지원 |
| 메모리 | 비트맵 물리 메모리 + 코어별 페이지 매거진, 모든 물리 메모리를 1GB 페이지로 직접 매핑 (없으면 2MB), 노는 코어가 빈 페이지를 미리 0으로 채움 (남은 메모리가 4 MB 밑이면 멈춤). 빈 페이지는 64개씩 한 번에 찾고, 메모리가 바닥나면 다른 코어 매거진에 든 페이지를 IPI로 돌려받음 |
| 멀티코어 | 코어마다 실행 큐·잠자기 목록·메일박스, 깨우기 IPI. 헤일메리 배분: 바쁜 프로그램은 전용 코어, 조는 프로그램은 공유 코어. 막 바빠진 스레드는 바로 믿고, 한 코어에 몰리면 바로 다시 나눔. 일이 쌓인 코어는 노는 코어에 바로 넘겨줌 |
| 인터럽트·타이머 | x2APIC (없으면 xAPIC), TSC 마감 타이머 (부팅 때 스스로 시험해서 될 때만), 노는 코어는 타이머 꺼짐 |
| 시스템 콜 | `syscall` 점프 테이블, 자주 쓰는 3개는 어셈블리 즉답, `SYS_BATCH`로 64개까지 한 번에, 호출 링 (넣어 두면 쉴 때 처리), 시간은 공유 페이지에서 시스템 콜 없이 |
| 권한 (Rabbit Gate) | 프로그램마다 uid와 능력 비트 (읽기, 쓰기, 실행, 네트워크, 종료, 관리), 시스템 콜마다 AND 한 번으로 확인 |
| 권한 핸들 (Key Hop) | 프로세스마다 핸들 표: 폴더, 다른 프로세스, 채널 끝을 권한 (읽기, 쓰기, 실행, 건네기, 복사, 회수, 기다리기, 멈추기)과 함께 쥠. 핸들 값은 프로세스마다 다른 무작위 키로 섞여 다른 프로세스에서는 아무 뜻이 없고, 닫힌 핸들은 세대 값으로 되살아나지 않음. 권한은 줄이기만, 만료 시간, 회수하면 모든 복사본이 한꺼번에 무효. 채널로 핸들 옮기기, 핸들을 주며 프로그램 시작, 폴더 안에 가둬 시작 (그 밖의 경로는 거부) |
| 암호 (libpxcrypto) | 프로그램용 암호 라이브러리: 서명 (Ed25519), 암호화 (XChaCha20-Poly1305), 키 교환 (X25519), 해시 (BLAKE3, SHA-256, HMAC), 비밀번호 해시 (Argon2id, 솔트 포함 문자열). 검증된 공개 구현 위에 Proxima 쪽 포장 (봉인, 키 유도, 상수 시간 비교, 쓰고 난 비밀 지우기)만 얹음. 커널은 `getrandom` (77번 호출)으로 ChaCha20 난수를 줌. BLAKE3는 CPU에 맞춰 SSE2·SSE4.1·AVX2 중에 고름 |
| 앱 신원과 샌드박스 (Sign Hop) | 디스크의 모든 프로그램은 빌드 때 서명됨 (끝에 붙는 256바이트: 앱 이름, 권한 목록, BLAKE2b 요약, Ed25519 서명). 커널은 실행 전에 검사해서 한 바이트라도 바뀐 프로그램은 실행하지 않고, 서명 없는 프로그램은 `/APPS/UNSIGNED` 폴더 안에서 파일만 쓰게 함. 서명된 앱은 받은 권한 목록만큼만 갖고 자기 폴더 `/APPS/<이름>`에 갇힘 (시스템 도구는 예외로 표시). 앱마다 기계 키에서 유도한 자기만의 키, 그 키로 봉인하는 비밀 저장소 (`px_secret_store`): 다른 프로그램이 파일을 복사해도 열지 못함. 검사 결과는 파일 캐시에 묶어 두 번째 실행부터는 다시 해시하지 않음 |
| 보증 부팅과 읽기 전용 시스템 (Boot Hop) | 부트로더가 커널 서명을 검사하고 한 바이트라도 바뀌었거나 다른 키로 서명된 커널은 부팅하지 않음 (Limine으로 돌아가는 길도 막음). 서명한 키를 TPM PCR 8에 기록하고, 기계 키는 TPM에 봉인: 부트로더 (PCR 4)와 커널 서명 키 (PCR 8)가 봉인할 때와 같을 때만 풀리고, 풀린 뒤에는 PCR 8을 한 번 더 늘려 그 부팅에서 다시 못 꺼냄. TPM이 없으면 예전처럼 예약 섹터에 둠 (TPM이 생기면 옮기고 평문을 지움). 프로그램은 읽기 전용, 커널과 부팅 파일은 읽기 전용 시스템 파일이라 관리 권한 없이는 바꾸거나 지울 수 없고, 관리 권한은 `tools/apps.txt`에서 따로 받은 앱만 가짐 |
| 페이지마다 서명 검사 (Page Hop) | 프로그램 서명이 4 KB 페이지마다 BLAKE2b-256 해시를 담은 표를 덮음 (애플 코드 서명과 같은 방식). 시작할 때는 서명과 해시표만 확인하고, 2 MB가 넘는 프로그램의 코드·상수 페이지는 프로그램이 처음 건드리는 순간 (페이지 폴트) 검사한 뒤 붙임 (작은 프로그램은 시작 때 한 번에 검사하는 쪽이 더 쌈). 바뀐 페이지는 프로그램에 닿기 전에 프로그램을 멈춤. 11 MB `vkdemo`의 첫 실행 싣기가 서명 전 수준으로 돌아오고, 실제로 쓰는 페이지 (27%)만 해시함. 한 번 검사한 페이지는 파일 캐시에 표시해 다음 실행부터 바로 붙임 |
| 파일·TCP 핸들 (Pass Hop) | 파일 하나만 가리키는 핸들 (읽기·쓰기 권한, 폴더 핸들에서 좁혀 만들 수도 있음): 받은 프로그램은 자기 폴더 밖이라도 그 파일 하나만 연다 (파일 고르기 창이 넘기는 것). 열린 파일과 TCP 연결·대기 소켓도 핸들에 담아 다른 프로그램에 넘길 수 있고 (읽던 자리, 쓰던 내용 그대로), 넘기는 동안은 아무도 못 쓰며 한 번만 받힌다. 받은 쪽은 네트워크 권한 없이도 그 연결로 주고받기만 함. 회수하거나 아무도 안 받고 버리면 그 자리에서 닫힘 |
| UEFI 보안 부팅 (Lock Hop) | 이 컴퓨터만의 보안 부팅 키 (PK, KEK, db; RSA-2048, `keys/sb`, git에 안 들어감)를 처음 빌드할 때 만들고 부트로더에 db로 서명함. 보안 부팅을 켠 펌웨어는 서명이 맞는 부트로더만 시작하고 (한 바이트 바꾼 것, 다른 키로 서명한 것, 서명 없는 것은 거절), 부트로더는 그 뒤에 예전처럼 커널 서명을 확인함. 예비 부트로더 Limine은 설정에 커널의 BLAKE2B를 박고 그 설정의 BLAKE2B를 Limine 안에 넣은 뒤 서명해서, 펌웨어 메뉴로 Limine을 바로 골라도 바뀐 커널이나 바뀐 설정은 시작하지 않음. 부팅 기록에 보안 부팅 켜짐·꺼짐·키 등록 모드를 남김. TPM 봉인은 서명 전후로 그대로 풀림 |
| 장치·능력 핸들 (Dev Hop) | 프로그램은 키보드, 마우스, 화면에 장치 핸들로만 닿는다. 콘솔이 `run +keys +mouse +screen 프로그램`으로 그 프로그램 하나에만 주고 (다른 프로그램에 넘길 수 없음), 키와 마우스는 입력 포커스를 쥔 동안 그 프로그램만 받고 콘솔은 못 받음. F12 (시리얼 콘솔은 Ctrl-])는 그 핸들을 끝내고 키를 콘솔로 되돌림. 화면 핸들의 읽기 권한은 화면 캡처. 카메라·마이크는 종류만 있고 드라이버가 없음. 능력도 핸들로 빌려줌: 파일 읽기·쓰기와 네트워크 능력을 담은 핸들을 쥔 프로그램은 닫거나 회수되거나 기한이 지날 때까지 그 능력을 씀 (앱 권한 한도를 넘지 않고, 스스로 버린 능력은 돌아오지 않음). 시스템 콜 문지기의 빠른 길은 그대로이고, 자기 능력으로 안 되는 호출만 핸들을 봄 |
| 예비 부팅 경로 (Fall Hop) | 펌웨어 메뉴에서 예비 부트로더 Limine으로 켜도 커널이 끝까지 부팅함: Limine에 커널이 실린 물리 주소를 물어 그 자리로 매핑 (우리 부트로더로 켤 때는 예전과 같음). Limine은 해시가 맞는 커널과 설정만 시작하고, 이 길로 켠 부팅에서는 TPM이 기계 키를 풀지 않으며 키는 그대로 남아 다음 정상 부팅에서 풀림. 함께 고친 것: 부팅 뒤 빈 칸을 세기 전에 파일을 지우면 디스크가 꽉 찬 것처럼 보이던 파일 시스템 버그 |
| 시작·끝내기 능력 핸들 (Run Hop) | 프로그램 시작과 끝내기 능력도 핸들로 빌려주고 되찾음 (관리 능력만 못 빌려줌). 빌린 시작 능력으로 시작한 자식은 부모 자신의 능력만 받음. 끝내기 능력이 있으면 번호로 이미 돌고 있는 프로그램의 프로세스 핸들 (기다리기, 끝내기)을 얻음 (`SYS_H_PROC`; 커널 작업과 관리 능력을 가진 프로그램은 제외) |
| 예비 부팅 경고 없애기 (Name Hop) | 디스크에 `limine.conf`의 긴 이름을 넣고 설정을 Limine 8 형식으로 바꿔서, Limine으로 켜도 옛 설정 경고 (20초) 없이 바로 부팅함. 커널 해시는 이 설정에, 설정 해시는 Limine 안에 묶임. 함께 고친 것: 디스크 FLUSH와 읽기 묶음이 명령 칸을 서로 기다려 4코어가 멈추던 교착 |
| 사용자 계정 (User Hop) | `useradd`·`login`·`logout`·`passwd`·`admin`으로 사용자 계정을 나눔. 비밀번호는 Argon2id (8 MiB)로 해시해 `/SYSTEM/USERS`에, 5번 틀리면 30초 잠김, 화면과 기록에 남지 않음. 계정이 있으면 콘솔은 잠긴 채 시작함. 사용자는 자기 홈 (`/HOME/<이름>`)에 갇히고 끝내기·관리 능력이 없으며, 그 사용자가 켠 앱은 `/HOME/<이름>/APPS/<앱>`에 갇히고 앱 키도 사용자마다 다름 |
| 사용자 폴더 암호화 (Vault Hop) | 사용자마다 무작위 홈 키를 로그인 비밀번호와 기계 키 (TPM)로 봉인해 두고, 로그인한 동안에만 홈 안의 파일을 XChaCha20으로 저장 판마다 새 값으로 암호화해 씀 (크기 그대로). 로그아웃하면 키를 지우고 그 사용자의 프로그램을 끝내며, 그 뒤에는 root도 그 홈의 파일을 알아볼 수 없고 거기 쓸 수도 없음. 비밀번호를 바꾸면 같은 키를 다시 봉인함. 함께 한 것: 4 KB 이상 저장을 디스크 4 KB 경계에 맞춰 놓기 |
| 앱 허락 묻기 (Ask Hop) | 시스템 도구가 아닌 앱은 네트워크 권한이 있어도 네트워크 없이 시작하고, 처음 쓰려는 순간 콘솔에서 물음. 키보드·마우스·화면 장치와 자기 폴더 밖의 폴더도 앱이 청하면 묻고, 예일 때 그것 하나만 핸들로 줌 (다른 프로그램에 넘길 수 없음). `y` 이번만, `a` 늘, `n` 아니요, `d` 절대. 늘·절대는 사용자·앱마다 `/SYSTEM/CONSENT`에 기계 키 MAC과 함께 남고, 밖에서 바꾸면 믿지 않음. `consent`로 보고 거둠. 화면은 매번 물음, 시스템 폴더와 다른 사용자 홈은 묻지도 않고 거절 |
| 빠른 암호화 (Fast Hop) | 홈 폴더 암호화의 ChaCha20을 벡터 레지스터로: SSE2로 4블록, AVX2로 8블록을 한꺼번에 (호스트에서 Monocypher의 약 2배·3.5배, QEMU에서 약 1.9배). 커널은 이 한 곳에서만 벡터 레지스터를 쓰고, 그동안 인터럽트를 끄고 프로그램의 벡터 상태를 내려놓았다가 돌려줌. 처음 쓸 때 Monocypher와 결과를 맞춰 보고 (다르면 Monocypher로), SSE2와 AVX2 중 빠른 쪽을 재서 고름 |
| 암호화 저장 겹쳐 내기 (Flow Hop) | 암호화된 홈에 저장할 때, 커널이 가진 버퍼는 파일 캐시가 평문을 가져간 뒤 그 자리에서 암호화 (두 번째 버퍼와 평문 지우기 없음). 256 KB를 암호화할 때마다 그 조각의 디스크 쓰기를 바로 내서, 디스크가 쓰는 동안 다음 조각을 암호화함 |
| 이름·크기 숨기기와 무결성 (Veil Hop) | 로그인한 사용자의 홈 안에서는 파일·폴더 이름도 암호화해 저장 (폴더마다 결정적인 SIV 방식: BLAKE2b 태그 + XChaCha20, base32), 크기는 Padmé 규칙으로 채워 감추고 참 크기는 파일 끝 블록에 암호화. 내용과 끝 블록에 Poly1305 태그를 붙여, 디스크에서 한 바이트라도 바뀐 파일은 읽기를 거절함. `ls`와 `stat`은 원래 이름과 크기를 보여 줌 |
| 홈 전체 무결성 (Map Hop) | 홈마다 이름·폴더·버전을 기록한 지도를 홈 키로 잠가 두고 (`/SYSTEM/<사용자>.VLT`), 저장마다 끝 블록에 버전 번호를 넣음. 로그인할 때 디스크와 맞춰서, 로그아웃해 있는 동안 지운 파일, 바꿔치기한 항목, 되살린 옛 버전, 복사한 항목을 알리고 바꿔치기·옛 버전·복사는 읽기를 막아 둠 (`vault`로 보고, `vault accept`로 열기). 정전 뒤에도 잘못 알리지 않도록 지도는 디스크를 비운 뒤에 씀 |
| 저장 이름 짧게 (Short Hop) | 홈 안의 저장 이름을 한 칸에 14비트 (한중일 한자 16384자 가운데 하나)로 써서, 14바이트까지의 이름은 디렉터리 항목 2칸 (58단계 형식 5칸), 37바이트까지 3칸 (9칸). 8바이트 BLAKE2b 태그가 이름의 무결성과 SIV를 겸하고, 옛 base32 이름도 그대로 열림 |
| 다른 코어와 암호화 나누기 (Crew Hop) | 홈 안의 512 KB 이상 저장·읽기는 64 KB 조각으로 나눠, 놀고 있는 코어가 XChaCha20과 Poly1305를 함께 맡음 (조각마다 따로 구한 태그 몫을 r^4096으로 이어 붙임). QEMU에서 4 MB 저장+sync 1코어 82~99 → 4코어 164~166 MB/s, 파일 캐시로 읽기 113~122 → 326~367 MB/s. 디스크의 `KERNEL.ELF`는 늘 같은 크기라, 커널이 커져도 재는 값이 흔들리지 않음 |
| 홈 통째 되돌리기 막기 (Count Hop) | TPM 칩 안의 카운터 (NV 인덱스, 올라가기만 함)를 로그인·로그아웃마다 올리고, 그 값과 사용자마다 마지막 두 지도의 태그를 기계 키 MAC을 붙인 기록에 둠. 디스크 전체를 예전 복사본으로 되돌리거나, 지도나 기록을 바꾸거나 지우거나, TPM에서 카운터를 지우면 로그인 때 홈의 모든 파일을 닫음 (`vault accept`로 엶). 정전에도 거짓 경보 없음. TPM이 없으면 하는 일 없음 |
| 홈 안 읽기 빠르게 (Read Hop) | 파일을 통째로 커널 버퍼에 읽을 때 디스크가 버퍼 자리에 바로 쓰고, 이어진 섹터는 한 명령으로 묶어 명령을 한꺼번에 냄 (예전에는 512바이트마다 명령 하나를 기다림). QEMU에서 암호화된 홈의 4 MB 읽기 4코어 7 → 282~486 MB/s, 1코어 → 136~160 MB/s. `cat`, `append`, 캐시가 꽉 찼을 때의 프로그램 싣기와 시스템 파일이 이 길을 씀 |
| 닫은 뒤 암호화 (Behind Hop) | 암호화된 홈의 큰 저장 (512 KB 이상)을 다른 코어들이 암호화하는 동안 닫기는 바로 돌아옴. 끝 블록, 태그, 디스크 쓰기는 다음 저장, 커밋 (저장이 2 ms 멈추면, fsync, 로그아웃), 그 파일을 디스크에서 읽는 쪽이 마무리하고, 디렉터리 항목은 여전히 데이터 다음에 디스크로 감. QEMU 4코어에서 홈의 4 MB 닫기 저장 161 → 305.5 MB/s (cmp 중앙값), 나머지 항목은 그대로. 코어가 1개면 예전 그대로 |
| 디스크 전체 암호화 (Disk Hop) | 기계 키가 TPM에 봉인돼 있으면 홈 밖의 파일 (계정, 허락 기록, 홈 지도, root 파일, 앱 데이터)도 홈 파일처럼 봉함: 내용은 XChaCha20, 크기는 채워 감추고, Poly1305로 무결성 확인, 이름도 숨김 (`EFI`·`HOME`·`SYSTEM`·`APPS`와 사용자 폴더 이름, 부트로더와 펌웨어가 읽는 파일은 그대로). 부팅 때 시스템 영역을 훑어 열고, 기계 키 없이 켜면 콘솔이 잠긴 채로 남음. TPM이 없으면 아무것도 바뀌지 않음 |
| 윈도우 프로그램 (Win Hop) | 64비트 윈도우 콘솔 프로그램 (.exe, PE32+)을 그대로 실행: `run "jq.exe .tags t.json"`. 커널이 exe와 Proxima가 직접 쓴 `NTDLL.DLL`·`KERNEL32.DLL`·`MSVCRT.DLL`을 올리고 (exe는 자리를 무작위로, 쓰기와 실행이 같이 되는 페이지는 거절) import를 묶음. `api-ms-win-crt-*`, `ucrtbase`, `vcruntime140` 같은 이름도 이 셋에서 찾음. kernel32는 파일·폴더·콘솔·메모리·스레드·잠금·시간·환경 등 약 330개, msvcrt는 C 라이브러리 약 700개 (printf·scanf·strtod·수학은 musl). 서명 없는 exe는 서명 없는 ELF처럼 `/APPS/UNSIGNED`에 갇힘. mingw로 만든 프로그램, Lua 5.4, GitHub 배포판 jq 1.7.1과 ripgrep 14.1.1이 1·4코어에서 돎 |
| exe 옆 DLL과 C++ 런타임 (Lib Hop) | exe가 들고 온 DLL을 시작 때와 `LoadLibrary`로 올림 (exe 폴더에서, 서명된 exe면 같은 앱 신원으로 서명된 DLL만, 겹치지 않는 무작위 자리, W^X). Visual C++ 프로그램용 `MSVCP140.DLL`을 Microsoft STL 소스로 빌드해 넣음 (iostream·locale·filesystem·thread·format 등 1553개 이름), `new`/`delete`·RTTI·`dynamic_cast`는 msvcrt에. Proxima TCP 위의 `WS2_32.DLL` (IPv4 TCP, select/WSAPoll). GitHub 배포판 llama.cpp b13773 (MSVC C++, DLL 20여 개)이 CPU별 DLL 13개를 훑어 고르고 llama 모델을 읽어 글을 만듦 (1·4코어). C++ 예외 전달은 아직 |
| 데스크톱 (Glass Hop) | Claude Design의 OS 디자인 (화면 초안)을 실제 화면으로: 잠금 화면, 메뉴 막대, 독, 런치패드, 찾기, 제어 센터, 알림 센터, 끌고 크기를 바꾸는 창, 밝은·어두운 테마. 커널 밖의 서명된 `DESKTOP.ELF`가 화면·키보드·마우스를 넘겨받아 plutovg와 Inter 글꼴로 그림. Terminal은 커널 콘솔 그 자체, File Explorer는 실제 디스크, System Monitor는 코어·메모리·프로그램, Settings는 진짜 계정·네트워크·시간대. F12는 콘솔로 돌아가는 보안 주의 키 |
| C++ 예외 처리 (Throw Hop) | 윈도우 프로그램의 `throw`가 `catch`에 닿음: 스택 되감기 (`.pdata`·UNWIND_INFO), 예외 보내기, Visual C++와 clang의 C++ 예외 표 (`__CxxFrameHandler3`·`4`), 소멸자, 다시 던지기, `exception_ptr`, SEH `__try`/`__except`/`__finally`. 커널은 그대로, 우리 kernel32·msvcrt 안에서. llama.cpp가 `-fit off` 없이 돎 |
| 잠금 화면 유리 시계와 움직임 (Motion Hop) | iOS 26·27 같은 잠금 화면: 세로로 늘린 큰 Liquid Glass 시계가 뒤의 사진을 휘어 보여 주고, 사진의 주인공 (산)이 시계 앞에 섬 (모델 없이 하늘을 찾아서). 포인터를 따라 사진과 시계가 따로 움직이고, 클릭하면 시계가 작아지며 비밀번호 칸이 올라옴. 작은 시계 모드. Settings의 "Teal" 색은 CachyOS 데스크톱처럼 Nord 회색 위의 청록 강조색. 창이 독에서 열리고 독으로 들어가며, 독은 macOS처럼 커지고 튐. 패널은 서서히 나타나고, "Reduce motion"으로 끔. 빌드하는 컴퓨터에서 화면을 그려 보는 시험 도구 (`user/desk/host`) |
| 시계 글꼴과 섬 (Island Hop) | 잠금 화면 시계의 글꼴 16가지를 Settings의 새 "Lock Screen" 쪽에서 미리 보고 고름 (늘리지 않은 글꼴, 얇은 유리, 산이 숫자를 가리지 않게 크기 맞춤, 비밀번호 화면의 작은 시계도 제 크기로 그림). 메뉴 막대 가운데의 검은 섬 (macOS의 Canopy 같은 기능을 직접 만듦): 실행 중인 프로그램과 그 출력, 권한을 묻는 프로그램, 바쁜 네트워크, 섬의 타이머를 보여 주고, 포인터를 올리면 펼쳐지며 누르면 해당 앱이 열림. 잠금 화면 시계 아래에도 같은 것을 보여 주는 줄 (켜고 끔). 모두 커널의 실제 값 |
| 프로그램이 프로그램을 (Pipe Hop) | 윈도우 프로그램이 다른 프로그램을 띄움: `CreateProcess`, 파이프 (`CreatePipe`, 표준 입출력 넘기기), 기다리기와 종료 코드, `TerminateProcess`, C 라이브러리의 `system`·`_popen`·`_spawnv`. 커널의 핸들로 띄우고 (윈도우 .exe와 명령줄), 파이프는 커널 채널. 서명 없는 프로그램은 자기 폴더 안의 프로그램만 띄움 |
| 윈도우 프로그램의 창 (Window Hop) | 윈도우 프로그램의 창 (`CreateWindowEx`)이 데스크톱에 앱 창처럼 뜸. 창 그림은 커널이 프로그램과 데스크톱 양쪽에 비춰 주는 메모리라 복사가 없음. Proxima가 직접 쓴 `USER32.DLL` (창, 메시지, 키 누름·뗌과 스캔 코드, 마우스, 타이머, 진짜 `MessageBox` 창), `GDI32.DLL` (DC, 비트맵, DIB, `BitBlt`·`StretchDIBits`, 선·도형·글자), `MSIMG32.DLL`. 제목 막대에 커널이 아는 프로그램 이름이 같이 나옴 |
| 윈도우 프로그램의 Vulkan (Vulkan Hop) | SwiftShader를 윈도우 라이브러리 `vulkan-1.dll`로도 빌드 (mingw). kernel32에 파이버 (`CreateFiberEx`, `SwitchToFiber`)를 직접 써서 SwiftShader의 작업 분배기가 돎. 윈도우 프로그램이 Vulkan 1.3으로 셰이더를 돌리고 데스크톱 창에 스왑체인으로 그림 |
| DirectX 11 (Direct Hop) | [DXVK](https://github.com/doitsujin/dxvk) 1.10.3으로 Direct3D 11·9와 DXGI를 Vulkan 위에. SwiftShader에 없는 기능은 있으면 쓰게 고치고, SwiftShader에 `shaderDrawParameters`를 구현, GCC로 만든 C++ 예외가 kernel32에서 되감기게 함. 데스크톱 창에 D3D11 삼각형 |
| 섬을 더 쓸모 있게 (Island Hop 2) | 음악 앱에서 나오는 곡을 섬에 (표지, 소리 따라 움직이는 막대, 펼치면 시간·진행·이전·재생·다음), 두 번째 활동은 섬 옆의 공, 2초 넘게 돈 프로그램이 끝나면 걸린 시간과 함께 "finished", 알림은 섬에서, 잠금 화면에 섬과 유리 카드 플레이어. 검색에서 "lock"이 Lock Screen을 먼저 찾음 |
| DirectX 12를 직접 (Twelve Hop) | Proxima가 직접 쓴 `d3d12.dll` (LGPL 없이): DXVK의 Vulkan 바탕과 DXBC 컴파일러, DXGI 스왑체인 위에 장치, 자원, 서술자 힙, 루트 시그니처, 파이프라인, 명령 리스트와 큐, 울타리. 셰이더 모델 6은 dxil-spirv로 (아직 시험 못 함). 데스크톱 창에 D3D12 삼각형 |
| 유리 섬과 보관함 (Shelf Hop) | 섬이 리퀴드 글래스로 (뒤를 굽혀 보여 주고, 밝기에 맞춰 글이 읽히게). 파일을 섬에 끌어 보관, 꺼내서 폴더에 복사, 음악·사진·터미널·탐색기로 넘기기. 탐색기의 복사 (폴더 통째, 진행률은 섬에) |
| DirectX 12의 나머지 (Heap Hop) | 힙과 놓인 자원, 쿼리 (타임스탬프·가려짐·통계), `ExecuteIndirect`, `ID3D12Device1~5` (파이프라인 스트림), 명령 리스트 1~4 (렌더 패스, 즉시 쓰기) |
| 화면 다듬기 (Polish Hop) | 파일 탐색기 (뒤로·앞으로, 경로 막대, 목록 보기, 종류가 보이는 파일 그림), 설정 (색 아이콘, 카드), 시스템 모니터 (코어마다 하는 일, 상태), 터미널 프롬프트 색, 빈 섬과 빈 알림 |
| 게임 소리 (Sound Hop) | 윈도우 프로그램의 소리: WASAPI (`MMDEVAPI.DLL`, 장치 열거·`IAudioClient`·렌더 클라이언트·시계·볼륨), XAudio2 2.8/2.9 (소스·서브믹스·마스터링 보이스, 콜백, X3DAudio), DirectSound 8 (버퍼, 반복 재생, 알림), `WINMM.DLL`의 waveOut과 타이머, `OLE32.DLL`의 COM 생성. 모두 직접 씀. 프로그램마다 소리 링을 데스크톱 믹서가 음악과 섞어 냄. 소리 칩은 AC'97 또는 인텔 HDA (노트북의 칩, 명세서대로 직접 씀) |
| 하드웨어 방어 | NX와 W^X (어떤 페이지도 쓰기와 실행이 동시에 안 됨, JIT는 쓰기로 만들고 실행으로 바꿈), 커널 코드는 읽기 전용, SMEP·SMAP (커널이 프로그램 메모리를 건드리는 곳은 사용자 주소 검사 뒤로 모음), 스택 카나리 (프로그램은 `AT_RANDOM`, 커널은 `make KSSP=1`로 부팅마다 무작위), 커널 스택 아래 16 KB 가드와 이중 오류 전용 스택, ASLR (C 프로그램은 static-pie로 코드·스택·힙·mmap 모두 실행마다 다른 자리), 커널 난수는 RDSEED/RDRAND를 섞은 ChaCha20 |
| 파일 시스템 | FAT32 읽기·쓰기 (만들기, 덮어쓰기, 덧붙이기, 지우기, 속성, 하위 폴더, 이름 바꾸기·옮기기). 긴 파일 이름 (VFAT, UTF-8로 한글 포함 255자, 대소문자 보존, 찾을 때는 대소문자 무시, 8.3 별칭 `NAME~N` 자동), 프로그램마다 작업 폴더. 이름 캐시 (찾은 항목의 자리를 기억하고, 쓸 때마다 디스크 캐시의 항목과 다시 맞춰 봄). 쓰기는 copy-on-write. 락 없는 섹터 캐시와 파일 캐시, FAT 섹터는 모아서 한 번에 씀, 저장할 때 데이터와 FAT 두 벌을 기다리지 않고 한꺼번에 보내고, 닫을 때도 그 쓰기가 끝나길 기다리지 않음 (버퍼는 파일 시스템이 넘겨받아 쓰기가 끝나면 돌려줌). 디렉터리 항목은 기다리지 않고 메모리에 모았다가 쉴 때 정해진 순서 (데이터·FAT → 디스크 캐시 비우기 → 항목 → 캐시 비우기 → 지운 공간 반납)로 내보내서, 전원이 나가도 파일 시스템이 깨지지 않음 (`tools/crashcheck.py`로 끊길 수 있는 상태 수천 개를 확인), `fsync`·`fdatasync`·`sync`는 그때까지의 저장을 정전에도 남게 함, 저장하는 동안 디스크를 기다리며 코어를 내줌, 파일을 프로그램에 복사 없이 매핑 |
| 드라이버 | AHCI SATA (읽기·쓰기, NCQ로 명령 32개까지 한꺼번에, 명령 하나에 페이지 여러 장, 완료 인터럽트: 큰 파일을 읽는 동안 같은 코어의 다른 프로그램이 돎, 기다리는 프로그램이 없으면 끄는 알림 줄이기), Intel e1000 랜카드 (받기 인터럽트), PS/2 키보드·마우스, 소리 (AC'97, 인텔 HDA), CMOS 시계, PCI, ACPI 전원 끄기·재시작, 시리얼 |
| 네트워크 | 이더넷, ARP, IPv4, ICMP (ping), UDP, DHCP, TCP (연결, 듣기, 재전송, 혼잡 창, 순서 바뀐 조각 보관, 창 크기 확장, SACK, ACK 묶기, 256 KB 링). 랜카드는 받는 칸 256개, 보낼 것을 모아 한 번에 알림. 같은 QEMU에서 Linux보다 빠름 (4코어 8 MB 올리기 104~129 대 94~106 MB/s, 내려받기 134~170 대 107~122) |
| 화면 | GOP 프레임버퍼, 창 관리자, 터미널. 배경은 한 번만 그리고, 창·독·커서가 있던 자리만 다시 그려 화면에는 바뀐 픽셀만 씀. 화면이 없으면 (서버, 연산 전용 기계, QEMU `-vga none`) 멈추지 않고 화면 없이 부팅해서, 셸과 커널 메시지를 시리얼 선으로 주고받음 |
| FPU·벡터 | XSAVE로 AVX/AVX2 상태까지 저장 (CPU가 되면 AVX-512도), 프로그램이 벡터 레지스터를 처음 쓸 때만 상태를 불러옴 |
| 스레드 | 한 프로세스 안에 스레드 256개까지 (주소 공간, 파일, 권한 공유), futex로 기다리기·깨우기 (해시 버킷, 기다리는 스레드가 없으면 잠금 없이 끝남), 스레드마다 TLS 포인터 (FS). 일이 떨어진 코어는 50 µs 동안 깨어 있어서, 그 사이 넘어온 스레드는 IPI 없이 바로 돎 |
| 프로그램 메모리 | 원하는 주소에 받기, 돌려주기, 읽기 전용으로 바꾸기 (mmap·munmap·mprotect에 해당). 프로세스당 1GB, 2MB 넘는 블록은 2MB 페이지로, 2MB 페이지 한가운데를 돌려줘도 나머지는 그대로. 다른 코어의 TLB는 IPI로 비움. 받을 때는 자리만 잡고 처음 쓸 때 채움 |
| C 라이브러리 | [mlibc](https://github.com/managarm/mlibc) (MIT)를 Proxima용으로 옮김: printf, malloc, stdio 파일, 시각, TLS, pthread(뮤텍스, 조건 변수)가 돎. 시계는 시스템 콜 없이 읽고, memcpy·strlen 등 8개는 SSE2로 바꿈 (`make CPU=v3` 이상으로 빌드한 프로그램은 그중 5개가 AVX2 판). malloc/free 앞에 스레드별 캐시를 둠 (작은 블록은 함수 호출 없이, 큰 블록은 매핑 없이 재사용). 다투는 뮤텍스는 잠들기 전 잠깐 돌아서 4스레드 잠금 덧셈이 거의 2배 빠름 ([third_party/mlibc-proxima](third_party/mlibc-proxima)) |
| C++ 라이브러리 | LLVM [libc++](https://libcxx.llvm.org/), libc++abi, libunwind (Apache 2.0 + LLVM 예외): 컨테이너, 문자열, 스트림, 예외, std::thread가 돎 ([third_party/libcxx-proxima](third_party/libcxx-proxima)) |
| Vulkan | Google [SwiftShader](https://github.com/google/swiftshader) (Apache 2.0): Vulkan 1.3을 CPU에서 돌림. 셰이더는 Subzero JIT가 x86-64 기계어로 바꿈. 연산 셰이더와 삼각형 렌더링이 리눅스 위 같은 코드와 같은 결과를 냄 ([third_party/swiftshader-proxima](third_party/swiftshader-proxima)) |

커널과 부트로더는 모두 직접 쓴 코드다. 바깥 코드는 출처만 밝히면 되는 라이선스 (MIT, BSD, Apache, zlib, CC0)만 쓰기로 했다.
GPL은 OS 전체를 GPL로 묶기 때문에 쓰지 않는다.

### 바깥 코드와 출처

| 무엇 | 라이선스 | 어떻게 |
|---|---|---|
| [mlibc](https://github.com/managarm/mlibc) (managarm 프로젝트) | MIT | C 라이브러리. 저장소에는 Proxima용 연결부와 mlibc에서 가져온 시작 코드 몇 개만 있고, `third_party/mlibc-proxima/build.sh`가 정해진 커밋을 받아 빌드한다. 라이선스는 `third_party/mlibc-proxima/LICENSE.mlibc` |
| mlibc가 빌드 때 받는 [frigg](https://github.com/managarm/frigg), [libsmarter](https://github.com/managarm/libsmarter) | MIT | mlibc 안에서 쓰는 C++ 도구. `libc.a`에 일부가 들어감 |
| mlibc가 빌드 때 받는 freestanding-c-hdrs, freestanding-cxx-hdrs, freestanding-lgrt (Mintsuki 외) | 0BSD | 컴파일러 없이 쓰는 표준 헤더와 런타임 함수. `libc.a`에 일부가 들어감 |
| [LLVM](https://github.com/llvm/llvm-project) libc++, libc++abi, libunwind (20.1.2) | Apache 2.0 + LLVM 예외 | C++ 표준 라이브러리, 예외, 스택 되감기. `third_party/libcxx-proxima/build.sh`가 정해진 태그를 받아 빌드하고, 소스는 고치지 않는다. 라이선스는 `third_party/libcxx-proxima/LICENSE.llvm` |
| [SwiftShader](https://github.com/google/swiftshader) (Google) | Apache 2.0 | CPU용 Vulkan 드라이버. `third_party/swiftshader-proxima/build.sh`가 정해진 커밋을 받아 우리 패치(`patches/`)를 얹어 빌드한다. 라이선스는 `third_party/swiftshader-proxima/LICENSE.swiftshader` |
| SwiftShader에 딸린 Subzero, llvm-subzero | University of Illinois/NCSA | 셰이더 JIT. 라이선스는 같은 폴더의 `LICENSE.subzero`, `LICENSE.llvm-subzero` |
| SwiftShader에 딸린 [marl](https://github.com/google/marl) (Google) | Apache 2.0 | 작업을 코어에 나누는 파이버 스케줄러. `LICENSE.marl` |
| SwiftShader에 딸린 [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools), [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) (Khronos) | Apache 2.0, MIT 형식 | SPIR-V 검사기와 문법 헤더. `LICENSE.spirv-tools`, `LICENSE.spirv-headers` |
| [DXVK](https://github.com/doitsujin/dxvk) 1.10.3 (Philip Rebohle, Joshua Ashton 외) | zlib/libpng | Direct3D 9·10·11과 DXGI를 Vulkan으로. `third_party/dxvk-proxima/build.sh`가 받아 `patch.py`로 고쳐 빌드한다. 고친 판이고, 고친 곳은 `// proxima:` 표시와 `proxima.diff`. 라이선스는 `third_party/dxvk-proxima/LICENSE.dxvk` |
| [DirectX-Headers](https://github.com/microsoft/DirectX-Headers) (Microsoft) | MIT | Direct3D 12 선언. `third_party/dxvk-proxima/build.sh`가 정해진 커밋을 받음. 라이선스는 `third_party/dxvk-proxima/LICENSE.DirectX-Headers` |
| [dxil-spirv](https://github.com/HansKristian-Work/dxil-spirv) (Hans-Kristian Arntzen), 딸린 bc-decoder (Baldur Karlsson), glslang의 SPIR-V 빌더, SPIRV-Headers | MIT, MIT, BSD-3, MIT 형식 | 셰이더 모델 6 (DXIL)을 SPIR-V로. `third_party/dxil-spirv-proxima/build.sh`가 정해진 커밋을 받아 빌드 (고치지 않음). 라이선스는 같은 폴더의 `LICENSE.*` |
| LLVM compiler-rt builtins | Apache 2.0 + LLVM 예외 | 설치된 clang에 딸린 `libclang_rt.builtins`를 C++ 프로그램에 함께 묶음 |
| [Limine](https://github.com/limine-bootloader/limine) 부트로더 바이너리 | BSD-2 | 서브모듈로 받아 디스크 이미지에만 넣음. 48단계부터 빌드 때 같이 든 `limine.c`로 호스트 도구를 만들어 커널 해시를 박은 설정의 해시를 `LIMINE.EFI`에 넣고 보안 부팅 서명을 붙임 |
| ChaCha20 (D. J. Bernstein, [RFC 8439](https://www.rfc-editor.org/rfc/rfc8439)) | 알고리즘 (코드는 직접 씀) | 커널 난수 `kernel/arch/random.c`. RFC 8439의 블록 함수를 보고 직접 썼고, 키를 쓸 때마다 바꾸는 방식 (fast key erasure, Bernstein의 글)으로 돌림 |
| [Monocypher](https://monocypher.org/) 4.0.3 (Loup Vaillant 외) | BSD-2-Clause 또는 CC0-1.0 | XChaCha20-Poly1305, X25519, Ed25519, Argon2id. `third_party/monocypher/`에 고치지 않고 넣음 (`LICENCE.md`). 커널도 프로그램 서명 검사에, 부트로더도 커널 서명 검사에 같은 파일을 씀 (`kernel/crypto/`, `boot/bootsig.c`) |
| [BLAKE3](https://github.com/BLAKE3-team/BLAKE3) 1.8.9 C 구현 (Jack O'Connor 외) | CC0-1.0 또는 Apache 2.0 | BLAKE3 해시. `third_party/blake3/`에 고치지 않고 넣음 (`LICENSE_CC0`, `LICENSE_A2`) |
| Poly1305 64비트 칸 배치: [poly1305-donna](https://github.com/floodyberry/poly1305-donna) (Andrew Moon) | public domain 또는 MIT | 58단계의 `kernel/include/poly1305_64.h`가 44·44·42비트 칸 셋과 64×64→128 곱셈이라는 배치를 따름. 코드는 직접 썼고 `tests/poly1305_test.c`가 Monocypher와 맞춰 봄 |
| SHA-256 ([FIPS 180-4](https://csrc.nist.gov/pubs/fips/180-4/upd1/final)), HMAC ([RFC 2104](https://www.rfc-editor.org/rfc/rfc2104)) | 알고리즘 (코드는 직접 씀) | `user/crypto/sha256.c` |
| [musl](https://musl.libc.org/) (Rich Felker 외, 77eea77) | MIT | 66단계의 `MSVCRT.DLL` 안: printf·scanf 몸체 (`vfprintf.c`, `vfscanf.c`), 숫자 읽기 (`floatscan.c`, `intscan.c`, `shgetc.c`), 수학 함수 `src/math`. `win/crt/musl/`에 넣고 (`COPYRIGHT`), 고친 곳은 파일 첫머리에 적음 (출력 통로와 이름) |
| [mingw-w64](https://www.mingw-w64.org/) GCC 13 | 도구만 (ZPL·GPL 런타임 예외) | 코드는 넣지 않음. 66단계 시험용 윈도우 프로그램 (`win/tests/`)을 빌드하는 데만 씀 |
| [Microsoft STL](https://github.com/microsoft/STL) (Microsoft, f3ae96af) | Apache 2.0 + LLVM 예외 | 67단계의 `MSVCP140.DLL`. `third_party/msstl/`에 `stl/inc`와 필요한 `stl/src`만 넣음 (`LICENSE.txt`, `NOTICE.txt`, 고친 곳은 `PROXIMA.txt`). `win/stl/build.sh`가 clang 20으로 빌드 |
| [plutovg](https://github.com/sammycage/plutovg) (Samuel Ugochukwu, e37550c) | MIT (안의 래스터라이저는 FreeType 프로젝트 라이선스) | 68단계 데스크톱의 도형 그리기와 배경화면 JPEG 읽기 (안에 든 stb_image). `third_party/plutovg/`에 고치지 않고 넣음 (`LICENSE`, `source/FTL.TXT`) |
| [stb_truetype](https://github.com/nothings/stb) v1.28 (Sean Barrett, 2186693) | public domain 또는 MIT | 68단계 데스크톱의 글자 그리기. `third_party/stb/`에 고치지 않고 넣음 (`LICENSE`) |
| [Inter](https://github.com/rsms/inter) 4.1 (The Inter Project Authors) | SIL OFL 1.1 | 데스크톱 글꼴 (Regular, Medium, SemiBold, Bold, Display SemiBold, 잠금 화면 시계의 Display Light·Medium·Bold·Black). `third_party/fonts/`, `third_party/fonts/clock/` (`Inter-LICENSE.txt`) |
| [Roboto Flex](https://github.com/googlefonts/roboto-flex) (The Roboto Flex Project Authors) | SIL OFL 1.1 | 잠금 화면 시계 글꼴 3가지 (키 큰 숫자, 좁은 숫자, 가는 숫자로 고정한 것). `third_party/fonts/clock/` (`OFL-robotoflex.txt`) |
| [Oswald](https://github.com/googlefonts/OswaldFont), [Outfit](https://github.com/Outfitio/Outfit-Fonts), [Instrument Serif](https://github.com/Instrument/instrument-serif), [Gloock](https://github.com/duartp/gloock), [Big Shoulders](https://github.com/xotypeco/big_shoulders), [Unbounded](https://github.com/googlefonts/unbounded), [Syne](https://gitlab.com/bonjour-monde/fonderie/syne-typeface) (각 Project Authors) | SIL OFL 1.1 | 잠금 화면 시계 글꼴. `third_party/fonts/clock/` (각 `OFL-*.txt`) |
| [Playfair Display](https://github.com/clauseggers/Playfair-Display) (The Playfair Display Project Authors) | SIL OFL 1.1 | 잠금 화면 시계의 "Didone" 글꼴. 글자를 줄이고 숫자를 바꾼 판이라 예약된 이름 대신 "Proxima Didone"으로 이름을 바꿈. `third_party/fonts/clock/ProximaDidone-Bold.ttf` (`OFL-playfairdisplay.txt`) |
| [Nord](https://github.com/nordtheme/nord) 색 팔레트 (Arctic Ice Studio, Sven Greb) | MIT | 데스크톱 "Teal" 색의 회색 값 (`user/desk/shell.c`) |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) 2.304 (The JetBrains Mono Project Authors) | SIL OFL 1.1 | Terminal 창 글꼴. `third_party/fonts/` (`JetBrainsMono-OFL.txt`) |
| mingw-w64 C 헤더 (`/usr/x86_64-w64-mingw32/include`) | 대부분 public domain, ZPL | 코드는 넣지 않음. 67단계에서 STL 소스를 컴파일할 때 C 라이브러리 선언으로만 씀 (`wchar.h`의 `mbstate_t` 부분은 빌드 폴더의 복사본에서 감쌈) |
| [llama.cpp](https://github.com/ggml-org/llama.cpp) b13773 배포판, `models/ggml-vocab-llama-spm.gguf`, `gguf-py` | MIT | 코드는 넣지 않음. 67단계 시험에서 윈도우 배포판을 그대로 돌리고, 어휘 파일과 `gguf-py`로 무작위 가중치 시험 모델을 만듦 |
| [swtpm](https://github.com/stefanberger/swtpm) (Stefan Berger 외) | BSD-3-Clause | 코드는 넣지 않음. QEMU에 붙이는 소프트웨어 TPM 2.0으로 봉인 시험과 `make run TPM=1`에만 씀 |
| [sbsigntools](https://git.kernel.org/pub/scm/linux/kernel/git/jejb/sbsigntools.git) `sbsign` (James Bottomley 외) | GPL-3.0+ (OpenSSL 예외) | 코드는 넣지 않음. 빌드 때 부트로더와 Limine에 보안 부팅 서명 (Authenticode)을 붙이는 데만 씀 |
| [efitools](https://git.kernel.org/pub/scm/linux/kernel/git/jejb/efitools.git) `sign-efi-sig-list` | GPL-2.0 / LGPL-2.1+ | 코드는 넣지 않음. 있으면 키 등록용 `.auth` 파일을 만드는 데만 씀 (`tools/sbkeys.py`) |
| [virt-firmware](https://gitlab.com/kraxel/virt-firmware) `virt-fw-vars` (Gerd Hoffmann) | GPL-2.0 | 코드는 넣지 않음. QEMU 시험용 OVMF 변수에 키를 넣고 보안 부팅을 켜는 데만 씀 |
| [QEMU](https://www.qemu.org/) `blklogwrites` 블록 드라이버 | GPL-2.0 | 코드는 넣지 않음. 정전 시험 때 QEMU가 디스크 쓰기와 캐시 비우기를 차례대로 기록하게 하는 데만 씀 (`tools/crashcheck.py`가 그 기록을 읽음) |

## 빌드

필요한 것: `clang`, `ld.lld`, `python3`. 실행하려면 `qemu-system-x86_64`와 OVMF(`ovmf.fd`). 윈도우 층의 `MSVCP140.DLL`에는 `clang-20`과 mingw-w64 C 헤더 (Debian/Ubuntu: `mingw-w64-x86-64-dev`)도 필요.

```
git clone --recursive https://github.com/nenoxcz/proxima
cd proxima
make            # bootloader.efi, kernel.elf, 사용자 프로그램, proxima.img
make run        # QEMU로 실행 (코어 4개, 시리얼은 터미널로)
make test       # 스케줄러 계획, 파일 이름, C 라이브러리 문자열 함수 단위 시험 (호스트에서)
make CPU=v3     # 프로그램을 x86-64-v3 CPU에 맞춰 빌드 (아래)
make run-headless  # 화면 장치 없이 실행: 셸이 이 터미널 (시리얼)로
make LOCKSTAT=0 # 잠금 통계 (`locks` 명령) 없이 커널 빌드
make run TPM=1  # 소프트웨어 TPM 2.0 (swtpm)을 붙여 실행: 기계 키가 부팅 과정에 봉인됨
make run SB=1   # 보안 부팅을 켠 펌웨어 (OVMF secboot)에 이 컴퓨터의 키를 넣고 실행: 서명된 부트로더만 시작됨
make sbkeys     # 보안 부팅 키만 만들기 (keys/sb: .crt .cer .esl, efitools가 있으면 .auth도)
```

C 라이브러리로 만든 프로그램(`chello`)까지 넣으려면 먼저 mlibc를 빌드한다 (clang 19 이상, meson, ninja 필요):

```
third_party/mlibc-proxima/build.sh   # build/sysroot에 헤더, libc.a, crt 파일
make                                  # sysroot가 있으면 chello, cthread, cbig도 이미지에 들어감
third_party/libcxx-proxima/build.sh  # (선택) libc++. cmake, clang 20, lld 20 필요
third_party/swiftshader-proxima/build.sh  # (선택) Vulkan. libc++ 다음에, python3도 필요
make                                  # libc++가 있으면 cxxtest, SwiftShader가 있으면 vkdemo도 이미지에 들어감
```

처음 빌드할 때 이 컴퓨터만의 서명 키가 `keys/dev.key`에 생긴다 (git에는 들어가지 않으니 남에게 주지 말 것).
커널은 그 키로 서명된 프로그램만 서명된 앱으로 본다. 프로그램마다 앱 이름과 권한은 `tools/apps.txt`에 있다.

서브모듈 없이 받았다면 `git submodule update --init`. 코어 수는 `make run SMP=2`처럼 바꾼다.
부팅하면 데스크톱 (`DESKTOP.ELF`)이 화면을 넘겨받는다. F12를 누르면 커널 콘솔로 돌아가고, 다시 누르면 데스크톱이 새로 시작한다.
콘솔만 쓰려면 `PX_NODESK=1 make`로 이미지를 만든다 (`/EFI/NODESK`). 배경화면 그림은 저장소에 없다: `user/desk/wallpaper.jpg`
(1280×800 JPEG)를 두고 빌드하면 들어가고, 없으면 그라디언트 배경을 그린다.
보안 부팅 서명에는 `openssl`과 `sbsign` (Ubuntu `sbsigntool`), QEMU에서 키를 넣은 펌웨어 변수를 만드는 데는
`virt-fw-vars` (Ubuntu `python3-virt-firmware`)가 쓰인다. 없으면 부트로더는 서명 없이 디스크에 들어가고, 보안 부팅을 끈
PC에서는 예전처럼 부팅한다. 실제 PC에 키를 넣는 방법은 `docs/RABBIT_HOP.md` 48단계에 있다.

Windows에서는 `build.bat` (부트로더는 보안 부팅 서명 없이 만들어진다).

네트워크까지 쓰려면 QEMU에 랜카드를 붙인다:

```
qemu-system-x86_64 -M q35 -m 512M -smp 4 \
  -drive if=pflash,format=raw,readonly=on,file=ovmf.fd \
  -drive file=proxima.img,format=raw -serial stdio -vga std \
  -netdev user,id=n0 -device e1000,netdev=n0
```

x2APIC를 쓰려면 QEMU 9.0 이상에서 `-cpu max`를 준다 (8.x TCG는 x2APIC를 흉내 내지 못한다).

### CPU에 맞춰 빌드하기

기본 빌드는 모든 x86-64 CPU에서 돈다. 돌릴 PC가 정해져 있으면 프로그램을 그 CPU에 맞춰 만들 수 있다:

```
make CPU=v2        # x86-64-v2 (SSE4.2, POPCNT: 2009년 이후 거의 모든 CPU)
make CPU=v3        # x86-64-v3 (AVX2, FMA, BMI2: 인텔 하스웰, AMD 젠 이후)
make CPU=v4        # x86-64-v4 (AVX-512)
make CPU=znver4    # 그 밖에 clang의 -march 이름 아무거나 (alderlake, native 등)
```

맞춤 빌드한 프로그램에는 필요한 등급을 적은 ELF 노트가 들어가고, 커널은 부팅 때 CPU 등급을 읽어 둔다 (커널이 켠
레지스터만 셈: AVX가 있어도 커널이 YMM을 저장하지 않으면 v3가 아님). 등급이 모자란 CPU에서 실행하면 첫 명령에서
죽는 대신 "This program needs an x86-64-v3 CPU" 같은 이유를 보여 주고 시작하지 않는다. 커널과 라이브러리는
맞춤 빌드와 상관없이 늘 기본으로 빌드된다. v3 이상으로 빌드한 C 라이브러리 프로그램은 memcpy, memcmp,
memchr, strlen, strchr을 AVX2 32바이트 판으로 링크한다 (고르는 검사 없이 바로). 기본 빌드는 예전 SSE2 코드
그대로라 아무것도 느려지지 않는다.

## 터미널 명령

앞글자만 쳐도 되고 한 글자 별칭이 있다. `a;b`로 잇고, `a&&b`는 앞이 성공할 때만,
`cmd*3`은 세 번, `k 3-5,7`처럼 범위, `!!`는 직전 명령, `!r`은 r로 시작한 직전 명령, Tab은 완성,
`? 이름`은 설명.

| 명령 | 별칭 | 하는 일 |
|---|---|---|
| `run 이름` | `r` | 프로그램 실행 (`r spin`). 작업 폴더에 없으면 루트에서 찾음. 앞에 `+keys`, `+mouse`, `+screen`을 붙이면 그 프로그램 하나에만 키보드·마우스·화면 캡처 핸들을 줌 (`r +keys +screen cdev`). F12를 누르면 키보드와 마우스는 콘솔로 돌아오고 그 핸들은 끝남 |
| `ps` / `kill PID` | `p` / `k` | 프로그램 목록 / 끝내기 (`k *`는 전부) |
| `ls [폴더]` / `cat 파일` | `l` / `c` | 파일 목록 / 내용. 경로는 `/a/b`, `../x`, 띄어쓰기가 든 이름은 `"My File.txt"` |
| `cd [폴더]` / `pwd` | `cd` / `pw` | 작업 폴더 바꾸기 (빈칸이면 루트) / 보기 |
| `mkdir` / `rmdir` / `mv 원래 새것` | `md` / `rd` / `mv` | 폴더 만들기 / 빈 폴더 지우기 / 이름 바꾸기·옮기기 (새것이 폴더면 그 안으로) |
| `write 파일 글` / `append` | `w` / `a` | 파일 쓰기 / 덧붙이기 (`\n`은 줄바꿈) |
| `touch` / `rm` / `attr` | `t` / `x` / `at` | 빈 파일 만들기 / 지우기 / 속성 (`+r -r +s +h`) |
| `df` / `sync` | `df` / `sy` | 디스크 공간과 쓰기 통계 / 기다리는 디렉터리 항목을 지금 디스크로 (끄기와 재시작은 알아서 함) |
| `mem` / `cpus` / `locks` | `m` / `cp` / `lk` | 메모리 / 코어별 사용률 / 락과 캐시 통계 |
| `uptime` / `echo` / `clear` | `u` / `e` / `cl` | 켜진 시간 / 글 출력 / 화면 지우기 |
| `serial on` / `alias` / `history` | `se` / `al` / `h` | 시리얼 출력 / 별칭 / 명령 기록 |
| `kbench` | `kb` | 커널 기본 동작 비용 (APIC, 타이머, CR3, IPI, 디스크 명령, 64KB 파일 쓰기·읽기·지우기) |
| `id` / `su uid` / `cap -글자` | `i` / `su` / `ca` | 내 권한 / 사용자 바꾸기 / 능력 버리기 |
| `date` / `lspci` | `d` / `pc` | 시계 (UTC) / PCI 장치 |
| `net` / `ping IP [횟수]` / `udp IP 포트 글` | `n` / `pi` / `ud` | 네트워크 상태 / ping / UDP 보내기 |
| `tcp` / `tcp drop N` | `tc` | TCP 연결 목록과 조각 수 / N번째 조각마다 버리기 (시험용, 관리자만) |
| `off` / `reboot` | `of` / `rb` | 전원 끄기 / 재시작 (관리자만) |

## 사용자 프로그램 (`user/`)

| 프로그램 | 하는 일 |
|---|---|
| `hello` | 화면 출력과 파일 읽기 |
| `spin` / `nap` | 계속 바쁜 프로그램 / 자주 자는 프로그램 |
| `storm` | yield, 파일 읽기, 묶음 호출, 매핑, 1ms 잠자기를 초당 몇 번 하는지 잼 |
| `bench` | 시스템 콜 왕복, 시간 읽기, 파일 읽기 비용 |
| `perm` | 권한 검사 시험 (관리자 13개, 일반 사용자 15개) |
| `chandle` | 권한 핸들 시험 (폴더 핸들, 권한 줄이기, 만료, 회수, 채널로 핸들 옮기기, 폴더에 갇힌 자식, 멈추기, 파일 핸들, 열린 파일·TCP 소켓 넘기기: 네트워크 권한 없이 폴더에 갇힌 자식이 넘겨받은 파일과 연결을 씀. 시험 기계에서 127.0.0.1:47100에 에코 서버가 돌면 실제 연결도 넘겨 봄. 49단계: 네트워크 능력 없는 자식에게 능력 핸들을 빌려주고 회수·기한·닫기로 끝내 봄) |
| `cdev` | 장치 핸들 시험. 콘솔에서 `run +keys +mouse +screen cdev`로 실행: 화면 구석을 캡처하고, 친 한 줄이 이 프로그램에만 가는지 (콘솔은 못 봄), 마우스 움직임, 핸들을 다른 프로그램에 못 넘기는지, F12 뒤에 키보드 핸들이 끝나는지 확인 |
| `ccrypt` | 암호 라이브러리 시험: 공개 시험 벡터 (RFC 8032, 7748, 9106, 4231, FIPS 180-4, BLAKE3 공식 벡터 35개, XChaCha 초안 A.3.1)와 속도 |
| `capps`, `capp` | 앱 신원 시험: `capps`가 `capp`을 서명된 채로, 서명을 잘라낸 채로, 머리·해시표·첫 명령·앱 이름·권한·서명을 한 바이트씩 바꾼 채로 실행해 봄 (큰 프로그램 `cxxtest`의 바뀐 첫 명령은 실행되기 전에 멈춰야 함). `capp`은 자기 폴더 밖을 못 보는지, 앱 키와 비밀 저장소가 되는지 확인하고, `capps`는 정보 탈취 프로그램처럼 `capp`의 비밀 파일을 복사해 열어 보고, 관리 권한 없이 프로그램·커널·부팅 파일을 바꾸거나 지울 수 없는지 확인 |
| `udp` | 호스트와 UDP 주고받기, ping 10번 |
| `netwait` | 오지 않는 UDP를 3초 기다림 (기다리는 동안 CPU를 쓰지 않는지 확인) |
| `tcp` | 호스트 10.0.2.2:7778에 TCP로 256KB 보내고 되돌아온 바이트 비교 (속도를 잴 때는 호스트 에코 서버에 TCP_NODELAY를 켬, 안 켜면 40 ms씩 멈춤) |
| `matmul` | 256×256 행렬 곱셈을 스칼라·SSE2·AVX2+FMA로, 스레드 1·2·4…개 (프로그램이 쓸 수 있는 코어 수까지)로 재고 답을 서로 맞춰 봄 (리눅스판은 `tools/linux-compare/lmatmul.c`, 같은 `matmul_core.h` 사용) |
| `pages` | 같은 64MB를 4KB 페이지와 2MB 페이지로 받아 받는 시간, 첫 쓰기, 무작위 읽기를 비교 |
| `cthread` (`user/libc/`) | mlibc pthread 시험 10개: 스레드 4개 잠금 덧셈, join 값, 스레드별 TLS, 조건 변수 왕복, pthread_once, 동시 malloc, 200번 연달아 만들기 |
| `cbench` (`user/libc/`) | C 라이브러리 벤치: 시계, malloc, memcpy·memset·strlen·strchr·memcmp·memchr·strcmp, snprintf, 뮤텍스, 스레드 만들기와 join (단계별), futex, 조건 변수 왕복, fread·fgetc. 전체를 5번 돌려 줄마다 가장 좋은 값을 찍음 |
| `cbig` (`user/libc/`) | 4MB 넘는 프로그램 시험: 초기값 데이터 6MB와 0 데이터 64MB를 읽고 써서 확인 |
| `cxxtest` (`user/libcxx/`) | libc++ 시험 15개: 컨테이너, 문자열, 20단 예외, 스마트 포인터, iostream, std::thread 4개, thread_local 소멸자, condition_variable, 스레드 안의 예외 |
| `vkdemo` (`user/vulkan/`) | SwiftShader Vulkan 시험: 연산 셰이더로 실수 100만 개 제곱, 256x256 삼각형 렌더링과 색 검사, 3차원 디스패치에서 모든 호출의 id 검사 (장벽 있는 것과 없는 것), 결과를 `TRI.PPM`으로 저장, 시간 측정. 메모리 1GB 이상에서 돌림 |
| `vmtest` | 메모리 받기·돌려주기·읽기 전용, 2MB 페이지 가운데 돌려주기, 스레드별 TLS, seek, 파일 정보, 시계, 긴 출력 시험 29개. 마지막에 다른 코어가 쓰던 메모리를 돌려준 뒤 그 코어가 읽으면 프로그램이 끝나는지 확인 (TLB 비우기 확인) |
| `cmp` (`user/libc/`) | Linux와 같은 소스로 재는 백엔드 비교: 시스템 호출, 스레드, 잠금, 조건 변수, malloc, 페이지 처음 쓰기, 64MB 풀기, memset·memcpy 16MB, 파일 쓰기·읽기, 열기·stat, 만들기·지우기, 잠자기. Linux 쪽은 `tools/linux-compare/cmp.sh` |
| `cdir` (`user/libc/`) | 폴더와 긴 이름 시험 49개: 중첩 mkdir, 한글·대소문자 섞인 긴 이름, 한 폴더에 긴 이름 40개 (폴더가 여러 클러스터로 자람), rename (대소문자만, 덮어쓰기, 폴더 옮기기), chdir·getcwd·상대 경로, 오류 코드 (EEXIST, ENOTEMPTY, ENOTDIR), 지운 파일·옮긴 폴더의 옛 경로가 이름 캐시에서 되살아나지 않는지. 루트에 `CDKEEP`이 있으면 만든 파일을 남겨 `tools/fatcheck.py`로 볼 수 있음 |
| `chello` (`user/libc/`) | mlibc 위에서 도는 첫 C 프로그램: printf, malloc 8MB, fopen·fread·fseek, stat, clock_gettime, nanosleep, strftime, `_Thread_local` |
| `tcpb` | TCP 벤치: 호스트(`tools/linux-compare/tcphost.py`)와 8 MB 올리기·내려받기 (바이트 확인), 256 KB 에코, 64 B 왕복 200번. Linux판은 `tools/linux-compare/ltcp.sh`, 창 확장·SACK 있는 상대가 필요하면 `lsrv.sh` |
| `ccrash` (`user/libc/`) | 정전 시험용 일거리: 스스로 검사합(FNV)을 품은 파일을 만들고 덮어쓰고 (절반은 닫기 전에 `fsync`), 긴 이름 파일과 폴더를 옮기고 지움. `tools/crashcheck.py`가 이 프로그램을 돌린 디스크 기록으로 전원이 끊긴 상태들을 만들어 검사 |
| `cmem` (`user/libc/`) | 메모리가 바닥날 때까지 1 MB씩 받아 페이지마다 씀 (`MEM=128M SMP=4`로 돌리면 다른 코어 매거진에서 페이지를 되찾는지 봄) |
| `httpd` | 80번 포트 웹서버, 요청 5개에 답함 (QEMU에 `hostfwd=tcp::8080-:80`을 주면 호스트에서 `curl 127.0.0.1:8080`) |

`user/proxima.h`가 시스템 콜 래퍼다. 스레드는 `px_thread_start` / `px_thread_join`, 메모리는 `px_mem_map`,
`px_vm_map` / `px_vm_unmap` / `px_vm_protect`.

프로그램은 시작할 때 스택에서 argc, argv, envp, aux 벡터 (AT_PHDR, AT_ENTRY, AT_RANDOM 등)를 받는다.
메인 스레드 스택은 사용자 주소 공간 맨 위에 128KB, 프로그램은 0x400000부터 4GB 아래까지 올라가고, 시간 페이지는 0x7FFF00000000에 있다.

## 숫자 (QEMU TCG, 하드웨어 가속 없음)

| 항목 | Proxima | Linux 6.8 (같은 조건) |
|---|---|---|
| getpid 왕복 | 35 ns | 450~523 ns |
| yield, 코어 4개·프로그램 3개 | 약 100만~130만회/초 | 31만~49만회/초 |
| 512B 읽기 (열기·닫기 포함) | 약 230만회/초 | 약 21만회/초 |
| 커널 부팅 | 약 0.1~0.2초 | 약 2.6~2.9초 |
| 켠 직후 RAM | 12MB | 38~44MB |
| 커널 파일 | 약 180KB | 15MB |
| 64MB 무작위 읽기, 2MB 페이지 (Proxima 4KB 페이지는 약 380ns) | 약 240ns | |
| 행렬 곱셈 SSE2, 스레드 1개 | 약 230~290 MFLOPS | 약 130 MFLOPS |
| 행렬 곱셈 SSE2, 코어 수만큼 스레드 (둘 다 4) | 약 1170 MFLOPS (코어 0을 빼던 때 3스레드 870) | 약 400~440 MFLOPS |
| Vulkan(SwiftShader) 삼각형 한 프레임, 코어 4개 (같은 날 같은 호스트) | 약 2.1~2.2 ms | 약 2.3~2.5 ms |
| Vulkan(SwiftShader) 연산 셰이더 실수 100만 개, 코어 4개 (리눅스도 같은 패치) | 처음 10번 중 가장 짧은 값 5.2 ms (21단계 6.8) | 21단계 때 잰 값 7.7 ms, 오래 돌리면 7.2~14.9 ms |
| Vulkan(SwiftShader) 연산 셰이더 실수 100만 개, 코어 1개 | 약 15 ms | 약 23 ms |
| `cmp` 메모리 복사 16MB, 코어 1개 | 약 2100~2400 MB/s | 약 1550~1700 MB/s |
| `cmp` 잠금 걸기+풀기 (다툼 없음) | 약 41~54 ns | 약 51~57 ns |
| `cmp` 방금 저장한 4MB 처음 읽기 | 약 1490 MB/s (코어 4개 2290) | 약 1160~1500 MB/s (코어 4개 1320) |
| `cmp` 64MB 풀기 (다 쓴 뒤) | 약 50~70 µs | 약 17~19 ms |
| `cmp` 4MB 파일 쓰고 `fsync` (정전에도 남음) | 약 200~225 MB/s | 약 109~116 MB/s |
| `cmp` 4KB 파일 만들어 쓰고 `fsync` | 약 0.44~0.71 ms | 약 4.5~5.3 ms |

TCG 숫자는 실제 CPU와 다르고 호스트 사정에 따라 10~40% 흔들린다. 재는 법과 단계별 전후 비교,
리눅스 비교의 공정하지 않은 점은 [docs/RABBIT_HOP.md](docs/RABBIT_HOP.md)에 있다.

다음에 할 보안 작업 (권한 토큰, 앱 샌드박스, 보증 부팅과 암호화 등)의 계획은 [docs/SECURITY_PLAN.md](docs/SECURITY_PLAN.md)에 있다.

## 폴더

```
boot/        UEFI 부트로더
kernel/
  arch/      GDT, IDT, APIC, SMP, ACPI, CPU 기능 확인
  mm/        물리 메모리, 페이지 테이블, 힙
  sched/     스케줄러, 헤일메리 배분, ELF 로더
  syscall/   시스템 콜과 Rabbit Gate
  fs/        FAT32, 섹터 캐시, 파일 캐시, 경로와 긴 이름 (fatname.c, 호스트에서 `make test`로 시험)
  drivers/   AHCI, e1000, 키보드, 마우스, PCI, RTC, 시리얼
  net/       네트워크 스택
  gui/       프레임버퍼, 창, 터미널
user/        사용자 프로그램 (user/libc/는 mlibc, user/libcxx/는 libc++, user/vulkan/은 SwiftShader로 빌드)
third_party/ 바깥 코드의 Proxima 연결부 (mlibc, libc++, SwiftShader)
tools/       디스크 이미지 만들기, FAT 검사 (fatcheck.py, 모든 폴더와 긴 이름), 정전 기록과 검사 (crashlog.py, crashcheck.py), 리눅스 비교
tests/       호스트 단위 시험
docs/        설계와 측정 기록
```

## 아직 없는 것

TCP 타임스탬프와 CUBIC, 섹터 캐시 채우기의 디스크 대기 중 잠들기 (파일 읽기와 저장은 잠듦),
PCID (에뮬레이터에서 시험할 수 없어 보류), 스레드별 TCP 연결 정리, 파일을 메모리에 매핑하는 mmap,
끝난 스레드의 스택 돌려주기.
