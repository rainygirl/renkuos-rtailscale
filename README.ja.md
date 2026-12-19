<img src="icon.png" width="64" align="left" alt="">

# RenkuOS 用 Tailscale

[English](README.md) · [Italiano](README.it.md) · 日本語 · [한국어](README.ko.md)

Tailscale を RenkuOS(Haiku)に移植した非公式ポートです。`tailscaled` デーモン、
`tailscale` CLI、そしてそれらのためのネイティブウィンドウ **R Tailscale** から
なります。Tailscale Inc. とは関係ありません。

![RenkuOS arm64 で接続中の R Tailscale](docs/rtailscale.png)

## pkgman でインストール

| システム | コマンド |
| --- | --- |
| arm64 | `pkgman add-repo https://pkgman.rainygirl.com/arm64`<br>`pkgman install renkuos_rtailscale` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64`<br>`pkgman install renkuos_rtailscale` |
| 32 ビット x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2`<br>`pkgman install renkuos_rtailscale_x86` |

`pkgman add-repo` が `Operation not supported` で失敗する場合、そのシステムの
ネットワークキットは TLS なしでビルドされています(RenkuOS arm64 イメージには
あります)。アドレスの `https://` を `http://` に置き換えてください。

パッケージは `tailscale`、`tailscaled`、R Tailscale(Deskbar -> Applications)、
Deskbar トレイの Tailscale アイコン、ログイン時にサービスを起動する launch
ジョブをインストールします。インストールすると再起動なしでサービスが起動し、
トレイにアイコンが入ります。R Tailscale もサービスが動いていなければ起動します。

サービスは動き続けるように見守られます。デーモンが止まると再び起動し、
失敗が続く間は待ち時間を少しずつ延ばします(続けて 5 回すぐに失敗すると
通知を 1 回出します)。ネットワークが変わったとき(Wi-Fi の再接続や
アドレスの変更など)に自分で追従しなかったノードは、再起動して接続し直します。
自分で切断したノードは切断されたままです。

## トレイアイコン

時計の隣のアイコンは 3x3 の点の暗いタイルで、角のバッジが状態を示します。
緑は接続済み、青は接続中、オレンジはサインインが必要、横線入りの赤は
サービスが動いていない(点も暗くなる)状態です。切断したノードはバッジのない
灰色のタイルです。ツールチップにはこのデバイスの tailnet IP、名前、tailnet が
表示されます。クリックすると **Connect**/**Disconnect**、**Sign in**
(サインインページを開く)、**Copy IP**、**Open admin console**、R Tailscale
を開く項目があります。**Remove from Deskbar** で取り除くと、それ以降は
表示されません。元に戻すには `/boot/system/apps` の `RTailscaleTray` を
実行してください。

すべてのアーキテクチャ(arm64、x86_64、そしてパッケージのリビジョン 6 からは
32 ビット x86)で、サービスは TUN インターフェースを使います。すべての
プログラムが tailnet に直接接続でき、MagicDNS の名前がシステム全体で
解決されます。そのため、サービスの実行中はシステムの `resolv.conf` が
置き換えられます。tailnet には IPv4 で接続します。IPv6 には、まだ公開済みの
イメージに入っていない修正を加えた Haiku のネットワークスタックが必要です。
ネットワークの変化(ケーブルや Wi-Fi のリンクが切れて戻るなど)には
サービスが自動で追従します。32 ビット x86 では、アドレスが変わるとランチャーが
デーモンを再起動します。詳細と代替動作は
[docs/PORTING.md](docs/PORTING.md#using-it) にあります。

同じ文書に、Tailscale SSH サーバー(`tailscale up --ssh`)、サブネットルートの
広告とこのマシンを exit node として提供する方法、他のデバイスを exit node
として使う方法(`tailscale set --exit-node=<名前>`)もあります。

または 1 行のコマンドでも入れられます。アーキテクチャに合うリポジトリを自動で選びます ([説明](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ja.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- renkuos_rtailscale
```

## サインイン

Deskbar -> Applications から **R Tailscale** を開き、**Sign in** を押します。
サインイン用のリンクが表示され、ブラウザで開かれます。リンクは別のデバイスで
開いてもかまいません。

## Taildrop

tailnet 内の他のデバイスとファイルを送受信できます。

- **送信**: Tracker からファイルを R Tailscale の一覧のデバイスにドロップするか、
  デバイスを選んで **Send file…** を押します。R Tailscale のウィンドウに
  ドロップしたファイルやコマンドラインで渡したファイルは、デバイスを選ぶまで
  待ちます。ターミナルからは `RTailscale --send デバイス ファイル...`
  (デバイスは名前、MagicDNS 名、アドレスのいずれか)、または Tailscale の
  `tailscale file cp ファイル デバイス:` を使います。
- **受信**: このデバイスに送られたファイルは `~/Downloads` に保存され、通知が
  出ます。通知をクリックするとファイルが開きます。別のフォルダーにするには
  `~/config/settings/tailscale/taildrop-folder` の 1 行目に書きます。

Taildrop は tailnet で許可されている必要があり(既定で許可)、同じユーザーの
デバイス間で使えます。

## チェックアウトからインストール

パッケージを使わず、`dist/<arch>/` をビルド済みのチェックアウトから:

```sh
./install.sh                 # ~/config/non-packaged にインストール、--uninstall で削除
```

## アンインストール

```sh
pkgman uninstall renkuos_rtailscale
```

32 ビット x86 で削除するパッケージは `renkuos_rtailscale_x86` です。

パッケージを削除または更新すると、動いているサービスを先に止めます(更新では
そのあと新しいサービスを起動します)。古いデーモンが次の起動まで残ることはありません。

## 32 ビット x86

32 ビット版のパッケージは `renkuos_rtailscale_x86` です。デーモンと CLI は別の、
ずっと大きなポートのもので、専用のランチャー(`tailscale-haiku`)、ビルド手順、
注意点があります。[`i386/`](i386/) を参照してください。リビジョン 6 からは、
64 ビット版と同じく TUN インターフェース、Tailscale SSH サーバー、サブネット
ルート、exit node を備えています。リビジョン 7 からは 64 ビット版と同じく
他のデバイスと UDP で直接つながり、直接の経路が見つからないときだけ DERP
リレーを経由します。リビジョン 8 からは Taildrop も使えます。

## AI の利用について

R Tailscale の一部は AI コーディングツール (Anthropic の Claude) の支援を受けて開発しました。
すべてのコードは作者がレビューし、テストしています。
