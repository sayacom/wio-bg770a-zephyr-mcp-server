# Wio BG770A + Zephyr

Seeed Wio BG770A (nRF52840 + Quectel BG770A, LTE-M) で Zephyr v4.5.0 を動かすための
west ワークスペース。

> [!IMPORTANT]
> これは作者が個人で作っているプロジェクトです。作者は株式会社ソラコムの社員ですが、業務として
> 作ったものではなく、ソラコムの製品やサービスの一部でもありません。**ソラコムはこのリポジトリの
> 内容をサポートしません**。ソラコムのサポート窓口に問い合わせないでください。
>
> 内容は **無保証** です。[LICENSE](LICENSE)（Apache License 2.0）のとおり、明示・黙示を問わず
> いかなる保証もなく、使ったことで生じた結果について作者は責任を負いません。

## セットアップ

Zephyr SDK と west が使える Python 環境を用意しておく
([Getting Started Guide](https://docs.zephyrproject.org/latest/develop/getting_started/index.html))。

```sh
git clone <this-repo> wio-bg770a-zephyr
cd wio-bg770a-zephyr
python3 -m venv .venv && source .venv/bin/activate
pip install west
west init -l manifest
west update
west packages pip --install
```

`zephyr/` と `modules/` は `west update` が取得するもので、このリポジトリでは管理しない。

## 構成

| パス | 内容 |
| --- | --- |
| `manifest/` | west のマニフェスト（Zephyr v4.5.0 に固定）とモジュール定義 |
| `boards/seeed/wio_bg770a/` | ボード定義（rev 1.1.0 既定 / 1.0.0） |
| `drivers/modem/quectel_bg770_ppp.c` | BG770A を CMUX なしの PPP で使うモデムドライバ |
| `drivers/sensor/grove_ultrasonic_ranger.c` | Grove 超音波距離センサ（SIG 1 本）のドライバ |
| `dts/bindings/` | 自作ドライバの devicetree バインディング |
| `apps/bg770a-mcp/` | センサの値を MCP のツールとして返すアプリ |
| `docs/` | 構成と、BG770A での PPP の扱いの説明 |

詳しくは [docs/architecture.md](docs/architecture.md) と [docs/bg770a-ppp.md](docs/bg770a-ppp.md) を参照。

## apps/bg770a-mcp

LTE-M（SORACOM Air）でつながり、Zephyr の MCP サーバでセンサの値や出力の操作を
AI から使えるようにする。

- USB の CDC ACM にシェルが出る（`app status` で記録の一覧、`app out <name> on <ms>` で出力の操作）
- 起動すると PPP でつなぎ、`ntp.soracom.io` で時刻を合わせる
- センサは 1 秒ごとに読んで、最新の値を記録として持つ

### ビルドと書き込み

つなぐ Grove のモジュールを snippet（`-S`）で選ぶ。

```sh
west build -p always -b wio_bg770a/nrf52840 apps/bg770a-mcp \
  -S grove-adxl345 -S grove-gps -S grove-ultrasonic
west flash -d build/bg770a-mcp-wio_bg770a/nrf52840
```

書き込みは、動いているファームのシェルで `bootloader` を実行するか、RESET を 2 回押して
`BOOT` ドライブを出してから行う。

### snippet

D / A は同じポートを使うので、ポートごとに 1 つだけ選ぶ。

| snippet | ポート | モジュール | 記録 / 出力 |
| --- | --- | --- | --- |
| `grove-adxl345` | I2C | Grove - 3-Axis Digital Accelerometer (±16g) | `accel_x` / `accel_y` / `accel_z` |
| `grove-lis3dh` | I2C | Grove Beginner Kit for Arduino の 3 軸加速度 | `accel_x` / `accel_y` / `accel_z` |
| `grove-bmp280` | I2C | Grove Beginner Kit for Arduino の気圧センサ | `pressure` / `baro_temp` |
| `grove-gps` | UART | Grove - GPS（NMEA, 9600 bps） | `latitude` / `longitude` / `altitude` / `gnss_sats` |
| `grove-ultrasonic` | D | Grove - Ultrasonic Distance Sensor | `distance` |
| `grove-button` | D | Grove - Button | `grove_button` / `grove_button_count` |
| `grove-magnet` | D | Grove - Magnetic Switch | `magnet` / `magnet_count` |
| `grove-led` | D | Grove - LED | 出力 `grove_led` |
| `grove-buzzer` | D | Grove - Buzzer（PWM で駆動） | 出力 `buzzer` |
| `grove-dht11` | A | Grove - Temperature & Humidity Sensor (DHT11) | `temperature` / `humidity` |

snippet が無くても、チップ温度 `die_temp`、基板のボタン `button` / `button_count`、
基板の LED（出力 `led`）は使える。Grove の出力は `CONFIG_APP_GROVE_OUTPUT_MAX_ON_MS`
（既定 5 秒）で自動的に止まる。

### MCP

HTTP の `:8080/mcp` で待ち受ける（認証なし）。外からは SORACOM Napter でポート 8080 を
一時的に公開してつなぐ。

```sh
claude mcp add --transport http wio-bg770a https://<Napter のホスト>:<ポート>/mcp
```

| ツール | 内容 |
| --- | --- |
| `list_sensors` | 記録の一覧。255 B を超えると `more: call with offset N` で続きを示す |
| `get_sensor` | 1 つの記録を JSON で返す（値、単位、経過秒、時刻） |
| `control` | 出力（LED やブザー）を on / off する。出力が 1 つも無いと登録しない |
| `send_to_unified_endpoint` | 正常な記録をまとめて Unified Endpoint に送る（60 秒に 1 回まで） |
