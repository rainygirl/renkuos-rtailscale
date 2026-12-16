# HaikuOS(32비트 x86)용 Tailscale

HaikuOS/x86(`haiku/386`)에서 Tailscale을 네이티브로 빌드·실행하기 위한 패치 모음입니다. 포트에 필요한 Go 런타임 수정도 함께 들어 있습니다.

포크가 아닙니다. 수정하지 않은 `tailscale/tailscale` 체크아웃에 적용하는 패치와, 빌드 스크립트, Go 툴체인 패치로 구성돼 있어 무엇을 왜 바꿨는지 그대로 확인할 수 있습니다.

영문 문서: [README.md](README.md)

## 구성

```
install.sh               Linux/macOS에서 크로스 빌드, HaikuOS에서 설치
apply.sh                 tailscale 체크아웃에 포트 적용
patches/                 tailscale 소스 변경분
go-runtime/              Go 툴체인 변경분 (gvisor, wireguard-go, pkg/sftp 포함)
build/                   build.sh, Makefile - haiku/386 빌드
scripts/                 run-native.sh (런처)
testdata/                lockstress.go - 스케줄러 hang 재현기
SSH.md                   HaikuOS에서 tailnet 호스트에 접속하기 (영문)
SSH.ko.md                같은 문서의 한국어판
```

## 빌드는 어디서 해야 하나

**HaikuOS 머신에서는 빌드할 수 없습니다.** Linux나 macOS에서 빌드해 바이너리를 옮겨야 합니다.

- Go 컴파일러는 Go로 작성돼 있어, 빌드하려면 이미 동작하는 Go가 필요합니다.
- 32비트 HaikuOS에는 출발점이 될 Go가 없습니다. `pkgman`에 x86_32용 `go` 패키지가 없습니다.
- 보통의 우회책인 "타깃에서 도는 툴체인을 크로스 빌드하기"(Go의 `src/bootstrap.bash`)도 여기서는 실패합니다. `cmd/vendor/golang.org/x/sys/unix`에 HaikuOS 지원이 없어 컴파일이 멈춥니다.

  ```
  x/sys/unix/fdset.go:15:12: undefined: FdSet
  x/sys/unix/ioctl_unsigned.go:34:47: undefined: Winsize
  ```

  `x/sys/unix`를 HaikuOS로 포팅하면 이 문제가 풀리고 기기 내 빌드가 가능해집니다. 다만 별개의 작업이며 이 포트의 범위가 아닙니다.

혹시 HaikuOS 박스에 동작하는 Go가 있다면 `install.sh`가 그것을 사용합니다. `GO_BOOTSTRAP=/path/to/go`를 넘기면 그 자리에서 빌드합니다.

빌드 호스트에는 Go가 **설치돼 있지 않아도 됩니다.** tailscale의 `tool/go`가 부트스트랩 툴체인을 알아서 내려받습니다.

## 설치

Linux 또는 macOS에서:

```sh
./install.sh --package tailscale-haiku386.tar.gz
scp tailscale-haiku386.tar.gz user@haiku-box:
```

지정된 버전의 tailscale을 clone하고, 포트를 적용하고, 패치된 Go 툴체인과 `haiku/386` 바이너리를 빌드해 아카이브를 만듭니다. Go 툴체인을 컴파일하므로 수 분 걸립니다.

그다음 HaikuOS 머신에서:

```sh
./install.sh --prebuilt tailscale-haiku386.tar.gz
```

`~/config/non-packaged/bin`에 설치됩니다.

| 바이너리 | 설명 |
| --- | --- |
| `tailscaled` | 데몬 |
| `tailscale` | CLI |
| `tailscale-haiku` | 런처: 데몬을 띄우고 노드 상태가 자리 잡을 때까지 기다린 뒤 계속 실행되도록 관리 |

`tailscale-haiku`로 시작하고 그대로 두면 됩니다. 백엔드는 저장된 설정으로 스스로
시작합니다. 로그인은 `tailscale up`(또는 R Tailscale의 **로그인**)으로 하며, 런처는
이제 이 명령을 직접 실행하지 않습니다. 예전에는 `--accept-dns=false`를 붙여 실행했고,
그것이 `--ssh`나 exit node 같은 설정을 덮어썼습니다. 환경에 `TS_AUTH_KEY`가 있으면
여전히 `tailscale up --auth-key`를 한 번 실행합니다. 그 뒤에도 데몬을 지켜봅니다. 데몬이 끝나거나 응답하지 않으면 다시 시작하고
(계속 그러면 간격을 점점 늘립니다), 네트워크 주소가 바뀌어도 다시 시작합니다.
이 포트의 데몬은 주소 변화를 스스로 따라가지 못하기 때문입니다. 단, 일부러
연결을 끊은 노드는 그대로 둡니다. `tailscale-haiku stop`은 둘 다 멈추고,
`TS_SUPERVISE=0`이면 예전처럼 데몬이 끝나기를 기다리기만 합니다.

### 직접 패치를 적용하려면

```sh
git clone https://github.com/tailscale/tailscale
cd tailscale && git checkout v1.102.0
/path/to/haiku386-port/apply.sh .
./haiku32/build.sh
```

`apply.sh`는 tailscale 버전이 다르면 절반만 적용된 트리를 남기지 않고 거부합니다. `HAIKU386_FORCE=1`로 우회할 수 있습니다.

## 다른 머신에 접속하기

런처는 TUN 인터페이스를 먼저 요청합니다(`--tun=tun,userspace-networking`, `TS_TUN`으로 바꿀 수 있음). Haiku의 터널 드라이버는 x86_gcc2 이미지에도 들어 있습니다. 그러면 시스템에 tailnet의 모든 기기로 가는 경로가 생기고 MagicDNS 이름이 풀리므로, `ping`과 `ssh`가 바로 닿고 다른 기기도 이 기기에 닿습니다. TUN 인터페이스, 라우터, `resolv.conf`, 네트워크 감시, Tailscale SSH, 서브넷 라우트와 exit node는 64비트 포트의 것입니다. 32비트 x86을 위해 무엇을 바꿨고 무엇이 여전히 다른지는 [docs/PORTING.ko.md](../docs/PORTING.ko.md#32비트-x86)를 보세요. 패키지 리비전 7부터는 데몬이 64비트에서처럼 피어와 UDP로 직접 연결하고(STUN, netcheck, 직접 WireGuard 경로) DERP 릴레이는 대체 경로로만 씁니다. 리비전 6까지는 DERP만 썼습니다.

터널 드라이버가 없으면 데몬은 userspace networking으로 전환하며, 이때는 운영체제의 트래픽을 라우팅하지 않습니다. 그럴 때는 ssh의 `ProxyCommand`로 `tailscale nc`를 사용하세요. [SSH.ko.md](SSH.ko.md)에 필수 옵션과 그 이유, 이름이 해석되지 않는 이유, 복사해 쓸 수 있는 재시도 래퍼가 정리돼 있습니다.

## Go 런타임 패치가 고치는 것

기반은 korli의 `haiku/386` 작업이고, 그 위에 다음을 얹었습니다.

| 패치 | 내용 |
| --- | --- |
| `go-haiku386.patch` | 기반 포트 (`build.sh`가 별도로 받아옴) |
| `go-haiku386-netpoll.patch` | 동작하는 `poll(2)` netpoller. accept/connect/read/write readiness 전달, `poll()` 호출 중 락 미보유 |
| `go-haiku386-preempt.patch` | 비동기 선점. `sigtramp`가 시그널 래퍼가 의존하는 레지스터를 보존함. 나머지 절반(스택에서 레지스터를 읽는 부분)은 signals 패치가 대체함 |
| `go-haiku386-sockets.patch` | 소켓을 netpoller에 등록. 이것이 없으면 트리 안의 모든 소켓 데드라인이 조용히 무효였음 |
| `go-haiku386-osyield.patch` | **startup hang.** `osyield()`가 `snooze()`의 64비트 `bigtime_t`를 32비트 워드 하나로 전달해 상위 절반이 스택 쓰레기값이 됐고, 그 "yield"가 사실상 영원히 잠들 수 있었음. 그것도 `lock2`의 스핀 단계에서 P를 쥔 채로 |
| `go-haiku386-mmap.patch` | `mmap`의 `off_t`에 있는 같은 종류의 결함. 런타임이 익명 매핑만 쓰므로 잠재적 |
| `go-haiku386-semacreate.patch` | 각 m의 세마포어를 첫 `lock2` 안이 아니라 m 생성 시점에 만들어, 런타임 임계구역에서 libc 할당이 일어나지 않게 함 |
| `go-haiku386-signals.patch` | **시그널을 받으면 프로세스가 죽었음.** 버전 없이 가져온 `sigaction`이 libroot의 BeOS 호환판에 연결되어 핸들러를 BeOS 방식(레지스터를 스택에, siginfo 없이)으로 불렀고, Go 핸들러가 null siginfo를 읽었음. SIGCHLD 때문에 `os/exec`를 쓸 수 없어 `ifconfig`도, TUN도, SSH도 불가능했음. `__sigaction`/`__sigprocmask`를 가져오고 SA_SIGINFO 프레임을 받음 |
| `go-haiku386-diag.patch.txt` | 선택 적용 진단. `build.sh`는 적용하지 않음. 일정 시간 아무것도 스케줄되지 않으면 `sysmon`이 스케줄러 상태를 덤프 |

`osyield` 가 버그입니다. 증상은 `main()` 이전에 프로세스가 얼어붙고, CPU는 0%, 실행 가능한 고루틴은 큐에 쌓이고, 유휴 스레드는 놀고 있는 상태였습니다. 스택 쓰레기값에 의존하므로 무작위처럼 보였고, `GOMAXPROCS=1`에서는 경합이 적어 `lock2`가 스핀 단계에 잘 도달하지 않아 드물게 발생했습니다. 

`testdata/lockstress.go`로 두 빌드를 번갈아 실행해 측정한 결과: 수정 적용 시 20회 중 hang 0회, 미적용 시 20회 중 12회.

이 포트 전반에 적용되는 교훈: **64비트 값을 받는 libc 함수는 386에서 인수 워드가 두 개 필요합니다.** 새로 추가하는 `sysvicall` 호출은 이 점을 반드시 확인하세요.

## tailscale 패치가 하는 일

데몬과 CLI 전반의 HaikuOS 지원입니다. 플랫폼 파일(`paths`, `safesocket`, `util/prompt`), LocalAPI 서버·클라이언트의 HaikuOS 전용 처리, DERP 및 control-plane 타임아웃, TUN 장치 없이 동작하는 userspace-networking 구성. 자세한 내용은 `apply.sh`가 설치하는 `haiku32/README.md`에 있습니다.

그 위에 64비트 패치(`../patches/`)의 Haiku 파일이 들어 있습니다. 라우터, `resolv.conf`, 네트워크 감시, Tailscale SSH, netstack의 서브넷과 exit node, exit node용 우회 경로, SIGTERM에 데몬이 반드시 끝나는 것까지입니다. 32비트 x86에 맞게 `net/netmon`의 구조체 크기와 오프셋은 포인터 크기를 따르도록 했습니다.

알려진 문제:

- 런처가 모든 것을 `GOMAXPROCS=1`, `GODEBUG=asyncpreemptoff=1`로 고정합니다. `osyield` 수정 이전의 설정이며 이후 재평가하지 않았습니다.
- 실패한 ssh 시도는 `tailscale nc` 프로세스를 남길 수 있고, 하나당 코어의 약 1/5을 소모합니다. 수거해야 합니다. SSH.ko.md 참고.
- Tailscale SSH 세션, 서브넷 라우트, exit node는 아직 로그인된 32비트 기기에서 시험하지 않았습니다. serve는 빌드에 들어 있지 않습니다.

## 라이선스

이 디렉터리의 포트 자체 산출물(스크립트, 재현기, 문서, 저작물로서의 패치 파일)은 MIT입니다. `LICENSE`를 참고하세요.

패치가 적용된 코드는 원래 라이선스를 유지합니다. tailscale 소스는 패치가 추가하는 파일까지 포함해 BSD-3-Clause, Copyright (c) Tailscale Inc & contributors입니다. Go 런타임 패치가 수정하는 코드는 BSD-3-Clause, Copyright (c) The Go Authors입니다. gvisor와 wireguard-go도 각자의 라이선스를 따릅니다.
