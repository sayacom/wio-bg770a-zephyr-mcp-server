# BG770A での PPP の扱い

`drivers/modem/quectel_bg770_ppp.c` は、Wio BG770A に載っている Quectel BG770A を Zephyr の
ネットワークスタックにつなぐモデムドライバである。この文書では、CMUX を使わない理由と、
接続・切断・復帰の流れ、Zephyr の部品との関係をまとめる。

## なぜ modem_cellular を使わないのか

Zephyr には汎用のセルラーモデムドライバ `modem_cellular` があり、v4.5.0 には BG770 用の
設定（compatible `quectel,bg770`）も入っている。`modem_cellular` は、UART を 3GPP TS 27.010 の
CMUX で多重化し、AT コマンド用と PPP 用のチャネルを同時に使う前提で作られている。

手元の BG770A（ファームウェア `BG770AGLAAR02A05_JP`）は `AT+CMUX` を受け付けない。
多重化の手段は Quectel 独自の `AT+EMUX` だけで、27.010 とは互換性がない。
そのため `modem_cellular` は初期化の途中で失敗する。

このドライバは多重化そのものを使わない。AT コマンドで初期化と発信をしたあと、
UART をそのまま PPP に渡す。

## 構成

Zephyr のモデム用の部品を組み合わせ、BG770A に固有の部分だけを書いている。

```mermaid
flowchart TB
    app["アプリ (ソケット)"]
    net["Zephyr ネットワークスタック<br/>IPv4 / TCP / UDP / DNS"]
    l2["PPP L2<br/>LCP / IPCP"]
    ppp["modem_ppp<br/>PPP フレーミング、net_if"]
    drv["quectel_bg770_ppp<br/>電源制御、AT 手順、復帰"]
    chat["modem_chat<br/>AT スクリプト"]
    be["modem_backend_uart"]
    uart["UART (uart1, ハードウェアフロー制御)"]
    mdm["BG770A"]

    app --> net --> l2 --> ppp
    drv -- "発信後に pipe を渡す" --> ppp
    drv --> chat
    chat --> be
    ppp --> be
    be --> uart --> mdm
```

| 部品 | 役割 |
| --- | --- |
| `modem_backend_uart` | UART を `modem_pipe` として扱えるようにする |
| `modem_chat` | AT コマンドを送り、応答や URC（`APP RDY` など）を照合する |
| `modem_ppp` | PPP のフレーミングと、PPP の `net_if` を受け持つ |
| PPP L2 | LCP / IPCP のネゴシエーション。IPv4 アドレスと DNS サーバを受け取る |
| このドライバ | 電源の入れ切り、AT による初期化と登録待ち、発信、切断からの復帰 |

devicetree の compatible は in-tree と同じ `quectel,bg770` を使う。`modem_cellular` と同時に
有効にならないよう、Kconfig は `depends on !MODEM_CELLULAR` にしている
（`modem_cellular` は既定では無効）。

## 接続の開始と停止

接続は PPP の `net_if` を上げ下げすることで始まり、止まる。間をつなぐのは device runtime PM
（デバイスごとの電源管理。PM は Power Management）である。使う側が `pm_device_runtime_get()` /
`pm_device_runtime_put()` で使用数を増減させ、0 から 1 になるとドライバの resume、0 に戻ると
suspend が呼ばれる。

1. アプリが `net_if_up()` を呼ぶ（PPP の iface は `NO_AUTO_START` なので自動では上がらない）。
2. PPP L2 が `modem_ppp` を start し、`modem_ppp` がモデムのデバイスに対して
   `pm_device_runtime_get()` を呼ぶ。
3. このドライバの `PM_DEVICE_ACTION_RESUME` で、接続の処理を専用のワークキューに積む。

`net_if_down()` では逆の順に `PM_DEVICE_ACTION_SUSPEND` が呼ばれ、PPP を止めてモジュールの
電源を切る。

このためドライバは `CONFIG_PM_DEVICE_RUNTIME` を必要とする。

## 接続までの流れ

```mermaid
sequenceDiagram
    participant D as ドライバ (ワークキュー)
    participant M as BG770A
    D->>M: PWRKEY を 500 ms 押す
    M-->>D: RDY, APP RDY
    D->>M: ATE0, AT+CMEE=1, AT+IFC=2,2
    D->>M: AT+CGMI / CGMM / CGMR / CGSN / CIMI / QCCID
    D->>M: AT+CGDCONT=1,"IP",APN
    D->>M: AT+CFUN=1
    loop 2 秒ごと (既定で最大 300 秒)
        D->>M: AT+CEREG?, AT+CSQ
        M-->>D: +CEREG: x,1 または x,5 で登録済み
    end
    D->>M: ATD*99***1#
    M-->>D: CONNECT
    Note over D,M: ここから UART は PPP 専用
    D->>D: modem_chat を外し、modem_ppp に pipe を渡す
```

- 起動完了は `APP RDY` で判断する。20 秒待っても来なければ `AT` を送り、応答があれば
  起動済みとみなす。
- 電源投入後に `APP RDY` が来ず、AT にも PWRKEY にも反応しない状態になることがある。
  その場合は RESET_N を 150 ms 引いてから、もう一度起動完了を待つ。
- ボードの devicetree は UART をハードウェアフロー制御にしている。BG770A の既定は
  フロー制御なし（`AT+IFC=0,0`）なので、`AT+IFC=2,2` で揃える。
- APN は `CONFIG_MODEM_QUECTEL_BG770_PPP_APN`（既定は `soracom.io`）。

## 接続中にできないこと

PPP を始めると UART は PPP 専用になり、AT コマンドは送れない。

- 電波強度（CSQ）や登録状態（CEREG）は、発信前に取った値を返す。
- IMEI、IMSI、ICCID、モデル名、ファームウェアの版も、接続前に取った値を返す。
- これらは Zephyr の cellular API（`cellular_get_signal()`、`cellular_get_modem_info()`、
  `cellular_get_registration_status()`）で読める。
- GNSS や SMS など、AT コマンドで使う BG770A の機能は、接続中は使えない。

## 切断と復帰

| 状況 | 動き |
| --- | --- |
| 初期化・登録・発信のどこかで失敗した | モジュールの電源を切り、10 秒 × 失敗回数（最大 `CONFIG_MODEM_QUECTEL_BG770_PPP_RETRY_MAX_DELAY_S`、既定 60 秒）待ってやり直す |
| 接続中に回線が切れた（`NO CARRIER` などで iface が落ちた） | `NET_EVENT_IF_DOWN` を受けて、電源を入れ直してから接続し直す |
| アプリが `net_if_down()` を呼んだ | 再接続はせず、PPP を止めて電源を切る |

データモードから AT コマンドに戻る操作（`+++`、`ATO`、DTR）は使わない。切れたあとの
モジュールの状態は分からないので、電源を入れ直して最初からつなぐ。

電源を切るときは PWRKEY を 700 ms 押し、VDD_EXT が落ちるのを最大 10 秒待つ。
データモード中は `AT+QPOWD` を送れないためである。落ちなければ RESET_N で起動し直させてから、
もう一度 PWRKEY を押す。

## 電源制御のピン

ピンの割り当てはボードの devicetree（`boards/seeed/wio_bg770a/wio_bg770a_nrf52840.dts`）にある。

| 信号 | nRF52840 | 極性 |
| --- | --- | --- |
| PWRKEY | P1.01 | オープンドレイン、Low アクティブ |
| RESET_N | P1.15 | オープンドレイン、Low アクティブ |
| VDD_EXT（電源状態） | P1.03 | モジュールの起動中は Low |
| MAIN_DTR | P1.04 | Low に固定 |

PWRKEY のパルス幅などのタイミングは、Seeed の WioCellular ライブラリ（Wio BG770A 用）に合わせている。

## Kconfig

| シンボル | 既定 | 内容 |
| --- | --- | --- |
| `CONFIG_MODEM_QUECTEL_BG770_PPP_APN` | `"soracom.io"` | `AT+CGDCONT` に渡す APN |
| `CONFIG_MODEM_QUECTEL_BG770_PPP_REGISTRATION_TIMEOUT_S` | 300 | 登録を待つ最長時間（秒） |
| `CONFIG_MODEM_QUECTEL_BG770_PPP_RETRY_MAX_DELAY_S` | 60 | やり直すまでの待ちの上限（秒） |
| `CONFIG_MODEM_QUECTEL_BG770_PPP_INIT_PRIORITY` | 90 | デバイスの初期化の優先度 |
| `CONFIG_MODEM_QUECTEL_BG770_PPP_WORKQ_STACK_SIZE` | 2048 | 接続処理を動かすワークキューのスタック |
