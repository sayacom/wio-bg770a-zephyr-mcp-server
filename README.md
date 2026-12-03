# Wio BG770A + Zephyr

Seeed Wio BG770A (nRF52840 + Quectel BG770A, LTE-M) で Zephyr v4.5.0 を動かすための
west ワークスペース。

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
