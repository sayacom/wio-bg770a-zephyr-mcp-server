# 構成

このリポジトリは Zephyr の west ワークスペースで、Zephyr 本体には手を入れていない。
自作のボード定義、ドライバ、アプリは、ワークスペースを Zephyr モジュールとして登録することで
ビルドに組み込んでいる。

```mermaid
flowchart LR
    subgraph ws["このリポジトリ"]
        manifest["manifest/<br/>west.yml, zephyr/module.yml"]
        boards["boards/seeed/wio_bg770a/"]
        drivers["drivers/<br/>modem/, sensor/"]
        dts["dts/bindings/"]
        app["apps/bg770a-mcp/"]
    end
    zephyr["zephyr/ (v4.5.0)"]
    modules["modules/ (hal_nordic など)"]
    manifest -- "west update で取得" --> zephyr
    manifest -- "west update で取得" --> modules
    manifest -- "module.yml で登録" --> boards
    manifest -- "module.yml で登録" --> drivers
    manifest -- "module.yml で登録" --> dts
```

## ワークスペース

- `manifest/west.yml` は Zephyr を v4.5.0 に固定し、`name-allowlist` で nRF52840 に要る
  モジュールだけを取得する。
- マニフェストはワークスペースのトップではなく `manifest/` に置いている。トップに置くと、
  west がワークスペース全体を 1 つのモジュールとして扱い、`zephyr/` まで含めてしまうためである。
- `manifest/zephyr/module.yml` が `boards/` をボードのルート、`drivers/` を CMake と Kconfig の
  入口、`dts/` を devicetree バインディングのルートとして Zephyr に見せる。

## ボード: `wio_bg770a`

`boards/seeed/wio_bg770a/` は Seeed Wio BG770A のボード定義である。

- SoC は nRF52840。基板に載っている Adafruit nRF52 Bootloader（Seeed 版、SoftDevice S140 v7）を
  前提に、アプリは 0x27000 から置き、UF2 で書き込む。uf2 ランナーは Board-ID
  `nRF52840-WioBG770A-v1` を照合する。
- コンソールは nRF52840 のネイティブ USB（CDC ACM）に出す。
- 基板の版を 2 つ持つ。違いは版ごとの overlay にある。
  - `1.1.0`（既定）: Grove 電源のイネーブル（P0.03）は High アクティブ。DC/DC の制御ピンを固定する。
  - `1.0.0`: Grove 電源のイネーブルは Low アクティブ。
- Grove コネクタは devicetree で表す。ピン配置は Seeed の Arduino BSP
  （`variants/Seeed_Wio_BG770A/variant.h`）に合わせている。

| コネクタ | ラベル | ピン |
| --- | --- | --- |
| Digital | `grove_d`（GPIO nexus） | 0 = P0.30、1 = P0.31 |
| Analog | `grove_a`（GPIO nexus） | 0 = P0.28（AIN4）、1 = P0.29（AIN5） |
| I2C | `grove_i2c`（`i2c0`） | SCL = P0.04、SDA = P0.05 |
| UART | `grove_uart`（`uart0`） | TX = P0.14、RX = P0.13 |

Grove の機器は `<&grove_d 0 GPIO_ACTIVE_HIGH>` のようにコネクタで参照する。別のポートに
つなぎ替えるときは、参照するコネクタを変えるだけで済む。Grove の電源は `vgrove`
（`regulator-fixed`）で、起動直後は切れている。

## ドライバ

| ファイル | compatible | 内容 |
| --- | --- | --- |
| `drivers/modem/quectel_bg770_ppp.c` | `quectel,bg770` | BG770A を CMUX なしの PPP でつなぐ。詳しくは [bg770a-ppp.md](bg770a-ppp.md) |
| `drivers/sensor/grove_ultrasonic_ranger.c` | `seeed,grove-ultrasonic-ranger` | Grove 超音波距離センサ |

Grove 超音波距離センサは、トリガとエコーを 1 本の SIG ピンで兼ねる。Zephyr の `hc-sr04` ドライバは
トリガとエコーに別々のピンを使うので、このモジュールには使えない。このドライバは、SIG を出力にして
パルスを出したあと入力に切り替え、エコーが High の間の長さを両エッジの割り込みで測る。
時刻は `k_cycle_get_32()`（nRF52840 では 32.768 kHz）で取るので、分解能は約 5 mm である。
距離は sensor API の `SENSOR_CHAN_DISTANCE`（メートル）で返す。

## アプリ: `apps/bg770a-mcp`

LTE-M でつながり、センサの値と出力の操作を MCP のツールとして提供する。

```mermaid
flowchart TB
    subgraph sensing["センシングタスク (1 スレッド)"]
        poll["ソースを一定間隔で poll"]
        req["依頼を処理 (k_msgq)"]
        recs[("レコード")]
        outs["出力の切り替えと自動オフ"]
    end
    sources["ソース<br/>die_temp, accel, barometer,<br/>hygrometer, gnss, distance, keys"]
    mcp["MCP サーバ<br/>(ワーカースレッド)"]
    ue["Unified Endpoint 送信"]
    shell["シェル<br/>app status / app out"]
    sntp["時刻合わせ<br/>(専用ワークキュー)"]

    sources --> poll --> recs
    mcp -- "レコードのコピーを読む" --> recs
    mcp -- "sensing_submit()" --> req --> outs
    mcp --> ue
    shell --> recs
    shell -- "sensing_submit()" --> req
    sntp -. "時刻" .-> recs
```

### センシングタスク（`src/sensing.c`、`src/sensing.h`）

アプリのセンサと出力の入出力は、すべてセンシングタスクの 1 本のスレッドで行う。

- **レコード**: 値を名前、値、単位、取得した時刻（Unix 時刻と起動からの経過）、状態
  （`ok` / `no_data` / `error`）、エラーコードとして持つ。`SENSING_RECORD_DEFINE` で定義する。
  一度も取れていない値や失敗した読み取りを、正しい値として返さないためである。
- **ソース**: デバイスを読む処理。`SENSING_SOURCE_DEFINE` で `init` と `poll` を登録する。
  `poll` は `CONFIG_APP_SENSING_INTERVAL_MS`（既定 1000 ms）ごとに呼ばれる。
- **出力**: LED やブザーなど。`SENSING_OUTPUT_DEFINE` で登録し、状態もレコードとして持つ。
  時間を指定して on にすると、タイマーで自動的に off に戻す。最長時間を持つ出力
  （Grove の出力は既定 5 秒）は、時間を省いてもその時間で止まる。
- ソース、出力、レコードは iterable section に置く。センサごとに 1 ファイルを足し、Kconfig で
  選ぶだけで増やせる。
- ほかのスレッド（MCP のワーカー、input のコールバック、シェル）は、デバイスに直接触らず、
  `sensing_submit()` でセンシングタスクに処理を依頼する。
- シェルの `app stop` で poll と依頼の処理を止めると、シェルからデバイスを自由に触れる。
  止めるときに出力はすべて off にする。

### センサと出力の選び方（snippet）

どの Grove モジュールをつなぐかは、ビルド時に snippet（`west build -S <name>`）で選ぶ。
snippet は devicetree のノード（例: `accel0` の別名を持つ ADXL345）を足し、Grove の電源を
起動時に入れる。アプリの Kconfig は、その別名やラベルがあるときだけ対応するソースを有効にする。

| ソース / 出力 | devicetree | 記録 / 出力名 |
| --- | --- | --- |
| `die_temp.c` | `temp` | `die_temp` |
| `accel.c` | 別名 `accel0` | `accel_x` / `accel_y` / `accel_z` |
| `barometer.c` | 別名 `baro0` | `pressure` / `baro_temp` |
| `hygrometer.c` | 別名 `hygro0` | `temperature` / `humidity` |
| `gnss.c` | 別名 `gnss0` | `latitude` / `longitude` / `altitude` / `gnss_sats` |
| `distance.c` | 別名 `distance0` | `distance` |
| `keys.c` | 別名 `sw0`、`grove_keys` の子 | `button`、各キーの label（状態と回数） |
| `gpio_outputs.c` | 別名 `led0`、`grove_outputs` の子 | 出力 `led`、各子の label |
| `pwm_outputs.c` | `grove_pwm_outputs` の子 | 各子の label（ブザーなど） |

`CONFIG_PM_DEVICE_RUNTIME`（device runtime PM、デバイスごとの電源管理）を有効にしているので、
device PM に対応したドライバは suspended の状態で起動する。そうしたドライバを使うソースと出力
（キー、加速度、GNSS、PWM）は、使う前に `pm_device_runtime_get()` で起こしている。

### MCP サーバ（`src/mcp.c`）

Zephyr v4.5 の MCP サーバ（実験的機能）を使い、Streamable HTTP で `:8080/mcp` に待ち受ける。
ツールは MCP のワーカースレッドで動き、レコードはコピーを読む。

| ツール | 内容 |
| --- | --- |
| `list_sensors` | レコードの一覧を 1 行ずつ返す |
| `get_sensor` | 1 つのレコードを JSON で返す（値、単位、経過秒、時刻） |
| `control` | 出力を on / off する。出力が 1 つも無いビルドでは登録しない |
| `send_to_unified_endpoint` | 状態が `ok` のレコードを Unified Endpoint に送る |

v4.5 の MCP サーバには、Kconfig で変えられない上限がある。

- ツールの結果は 255 バイトで切られる。`list_sensors` は収まらない分を `offset` 引数で続きから返す。
- `tools/list` は全ツールの名前、説明、入力スキーマを 1024 バイトに詰める。超えると応答が
  返らないので、説明は短くしている。
- 説明の文字列はエスケープされないので、`"` を含めない。

`control` の説明と入力スキーマ（出力名の enum）は、ビルドに含まれる出力から起動時に作る。

### Unified Endpoint への送信（`src/unified_endpoint.c`）

`http://uni.soracom.io/` に、状態が `ok` のレコードを `{"名前": 値, ...}` の JSON で POST する。
SIM で認証されるので、デバイスに認証情報は置かない。送り先（Harvest Data など）は SIM グループの
設定で決まる。送りすぎないよう、`CONFIG_APP_UE_MIN_INTERVAL_S`（既定 60 秒）より短い間隔では送らない。

送信は MCP のワーカースレッドで行い、LTE-M 越しに数秒かかる。MCP サーバは応答が既定の 500 ms に
間に合わないと SSE に切り替えるので、`CONFIG_MCP_HTTP_TIMEOUT_MS` と
`CONFIG_MCP_TOOL_IDLE_TIMEOUT_MS` を 20 秒に延ばし、同じ応答で結果を返している。

### 時刻合わせ（`src/clock_sync.c`）

PPP がつながると（`NET_EVENT_L4_CONNECTED`）、SNTP で `SYS_CLOCK_REALTIME` を合わせる。
問い合わせ先は `ntp.soracom.io`、だめなら `ntp.nict.jp`。失敗したら 30 秒後に、成功したら
6 時間ごとに合わせ直す。

- 問い合わせは DNS の解決を含めてブロックするので、専用のワークキューで行う。v4.5 の USB CDC ACM は
  システムワークキューで動くので、そこで待つとコンソールが止まる。
- PPP では DNS サーバの登録が IPv4 アドレスより先に通知されるので、合図には L4 接続を使う。

時刻が合う前に取った値は、レコードの時刻を持たない（経過時間だけを持つ）。

### 起動の流れ（`src/main.c`）

1. `CONFIG_APP_NET_AUTOSTART`（既定で有効）なら、PPP の `net_if` を上げる。ここから
   モデムの電源投入、登録、発信まで、ドライバが進める。
2. MCP サーバを起動する。待ち受けは全アドレスなので、PPP がつながる前に始めてよい。
3. センシングタスクは自分のスレッドで動き始める（`CONFIG_APP_SENSING_AUTOSTART`）。
