<img src="icon.png" width="64" align="left" alt="">

# RenkuOS용 Tailscale

[English](README.md) · [Italiano](README.it.md) · [日本語](README.ja.md) · 한국어

Tailscale을 RenkuOS(Haiku)로 옮긴 비공식 포트입니다. `tailscaled` 데몬,
`tailscale` CLI, 그리고 이 둘을 위한 네이티브 창 **R Tailscale**로 이루어져
있습니다. Tailscale Inc.와는 관련이 없습니다.

![RenkuOS arm64에서 연결된 R Tailscale](docs/rtailscale.png)

## pkgman으로 설치

| 시스템 | 명령 |
| --- | --- |
| arm64 | `pkgman add-repo https://pkgman.rainygirl.com/arm64`<br>`pkgman install renkuos_rtailscale` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64`<br>`pkgman install renkuos_rtailscale` |
| 32비트 x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2`<br>`pkgman install renkuos_rtailscale_x86` |

`pkgman add-repo`가 `Operation not supported`로 실패하면 그 시스템의 네트워크
키트가 TLS 없이 빌드된 것입니다(RenkuOS arm64 이미지에는 있습니다). 주소의
`https://`를 `http://`로 바꿔 쓰세요.

패키지는 `tailscale`, `tailscaled`, R Tailscale(Deskbar -> 응용 프로그램),
Deskbar 트레이의 Tailscale 아이콘, 로그인할 때 서비스를 시작하는 launch
작업을 설치합니다. 설치하면 재부팅 없이 바로 서비스가 시작되고 트레이에
아이콘이 들어갑니다. R Tailscale도 서비스가 실행 중이 아니면 직접 시작합니다.

서비스는 계속 실행되도록 관리됩니다. 데몬이 멈추면 다시 시작하는데, 계속
실패하면 기다리는 간격을 점점 늘리고(연속으로 다섯 번 금방 실패하면 알림을
한 번 띄웁니다), 네트워크가 바뀌었을 때(Wi-Fi가 다시 연결되거나 주소가
바뀌는 등) 스스로 따라가지 못한 노드는 다시 시작해 다시 연결합니다. 직접
연결을 끊은 노드는 끊긴 채로 둡니다.

## 트레이 아이콘

시계 옆 아이콘은 3x3 점이 찍힌 어두운 타일이고, 모서리의 배지가 상태를
나타냅니다. 초록은 연결됨, 파랑은 연결 중, 주황은 로그인 필요, 가로줄이 있는
빨강은 서비스가 실행 중이 아님(점도 어두워짐)입니다. 연결을 끊은 노드는 배지
없는 회색 타일입니다. 툴팁에는 이 기기의 tailnet IP와 이름, tailnet이
나옵니다. 클릭하면 **연결**/**연결 끊기**, **로그인**(로그인 페이지를 엶),
**IP 복사**, **관리 콘솔 열기**, R Tailscale 열기가 있습니다. **Deskbar에서
제거**를 누르면 다시 나타나지 않습니다. 되돌리려면 `/boot/system/apps`의
`RTailscaleTray`를 실행하세요.

모든 아키텍처(arm64, x86_64, 그리고 패키지 리비전 6부터는 32비트 x86)에서
서비스가 TUN 인터페이스를 씁니다. 모든 프로그램이
tailnet에 바로 접속하고 MagicDNS 이름이 시스템 전체에서 풀리며, 이를 위해
서비스가 도는 동안 시스템의 `resolv.conf`가 바뀝니다. tailnet에는 IPv4로
접속합니다. IPv6는 아직 배포된 이미지에 들어 있지 않은 수정이 적용된 Haiku
네트워크 스택이 있어야 합니다. 네트워크 변화(케이블이나 Wi-Fi 링크가
끊겼다 돌아오는 것 등)는 서비스가 스스로 따라갑니다. 32비트 x86에서는 주소가
바뀌면 실행기가 데몬을 다시 시작합니다. 자세한 내용과 대체
동작은 [docs/PORTING.ko.md](docs/PORTING.ko.md#사용)에 있습니다.

같은 문서에 Tailscale SSH 서버(`tailscale up --ssh`), 서브넷 라우트 광고와
이 기기를 exit node로 제공하는 방법, 다른 기기를 exit node로 쓰는 방법
(`tailscale set --exit-node=<이름>`)도 있습니다.

또는 명령 한 줄로 설치할 수도 있습니다. 아키텍처에 맞는 저장소를 알아서 고릅니다([설명](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ko.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- renkuos_rtailscale
```

## 로그인

Deskbar -> 응용 프로그램에서 **R Tailscale**을 열고 **로그인**을 누릅니다.
로그인 링크가 표시되고 브라우저로 열립니다. 링크는 다른 기기에서 열어도
됩니다.

## Taildrop

tailnet의 다른 기기와 파일을 주고받을 수 있습니다.

- **보내기**: Tracker에서 파일을 R Tailscale 목록의 기기 위로 끌어다 놓거나,
  기기를 고르고 **파일 보내기…**를 누릅니다. R Tailscale 창에 놓거나 명령줄로
  넘긴 파일은 기기를 고를 때까지 기다립니다. 터미널에서는
  `RTailscale --send 기기 파일...`(기기는 이름, MagicDNS 이름, 주소 중 하나)
  또는 Tailscale의 `tailscale file cp 파일 기기:`를 씁니다.
- **받기**: 이 기기로 온 파일은 `~/Downloads`에 저장되고 알림이 뜹니다. 알림을
  누르면 파일이 열립니다. 다른 폴더를 쓰려면
  `~/config/settings/tailscale/taildrop-folder` 파일 첫 줄에 적습니다.

Taildrop은 tailnet에서 허용되어 있어야 하고(기본값은 허용), 같은 사용자의
기기끼리 동작합니다.

## 체크아웃에서 설치

패키지 없이, `dist/<arch>/`가 빌드된 체크아웃에서 설치합니다.

```sh
./install.sh                 # ~/config/non-packaged에 설치, --uninstall로 제거
```

## 제거

```sh
pkgman uninstall renkuos_rtailscale
```

32비트 x86에서 제거할 패키지는 `renkuos_rtailscale_x86`입니다.

패키지를 제거하거나 업데이트하면 실행 중인 서비스를 먼저 멈춥니다(업데이트는
그다음 새 서비스를 시작합니다). 그래서 옛 데몬이 다음 부팅까지 남아 있지 않습니다.

## 32비트 x86

32비트 패키지는 `renkuos_rtailscale_x86`입니다. 데몬과 CLI는 별도의 훨씬 큰
포트에서 나오며, 자체 실행기(`tailscale-haiku`)와 빌드 방법, 참고 사항이 따로
있습니다. [`i386/`](i386/)를 보세요. 리비전 6부터는 64비트 패키지에 있는 TUN
인터페이스, Tailscale SSH 서버, 서브넷 라우트와 exit node를 똑같이 갖췄습니다.
리비전 7부터는 64비트 패키지처럼 다른 기기와 UDP로 직접 연결하고, 직접 경로를
찾지 못할 때만 DERP 릴레이를 거칩니다. 리비전 8부터는 Taildrop도 됩니다.

## AI 사용 고지

R Tailscale의 일부는 AI 코딩 도구(Anthropic Claude)의 도움을 받아 개발했습니다.
모든 코드는 작성자가 검토하고 테스트했습니다.
