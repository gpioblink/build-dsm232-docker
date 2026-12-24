# DSM-232 Full HD プレーヤー

カーネルを SDK の生成時から変更せずに使う場合は [stock/README.md](stock/README.md) を参照してください。
このブランチの純正 SDK カーネル版は [legacy/README.md](legacy/README.md) を参照してください。以下の 7.3 用手順はメディア用 rootfs の準備にも使用します。

## 操作

FAT32 の USB メモリに動画を置き、プレーヤーを起動します。対応するコーデック、コンテナ、ビットレートは内蔵 SDK の制限を受けます。まず 1920×1080 の H.264 MP4 で試してください。選択した動画を繰り返し再生します。

1. テレビに表示された G-Player- で始まる Wi-Fi に接続します。パスワードと6桁の操作 PIN は起動ごとに変わります。自動的に案内が出ない端末ではブラウザーで http://192.168.8.1/ を開いてください。
2. PIN を入力して、動画の一覧から再生したいファイルを選びます。再生、一時停止、停止、前後の動画、最初からの再生、接続情報の再表示に対応します。
3. 「Wi-Fi」で接続先を指定すると、本体のアクセスポイントを止めて子機に切り替えます。2.4 GHz の WPA2 パーソナル、オープン、旧機器用 WEP に対応します。IP アドレスを DHCP で取得したら、テレビに接続用 URL を約20秒表示します。操作端末も同じ LAN に切り替え、表示されたアドレスを開きます。
4. 本体ボタンは初期状態で、1回で次の動画、長押しで接続情報、2回で前の動画、3回で再生・一時停止です。長押しは約0.9秒、連続押下の間隔は約0.38秒以内です。設定画面で変更できます。接続情報を再表示できる操作をひとつ残すと便利です。
5. 前面 LED は常時オン、常時オフ、USB 読み取り連動を選べます。連動時は実際のブロック読み取りを検出して約180ミリ秒点灯します。キャッシュからの再生中は消灯することがあります。

## 接続の復旧と設定の保存

- Wi-Fi は本体の純正設定用 NAND 区画（filesystem、JFFS2）の runconfig/GPLAY.NET に保存します。ボタンと LED は動画と同じ FAT USB メモリの GPLAY.CFG に保存します。設定更新時だけ書き込みます。読み取り専用メディアや ext4 ではボタンと LED は保存できません。
- 設定した Wi-Fi に接続できない場合や DHCP に失敗した場合は、本体のアクセスポイントに戻ります。次回の起動でも保存先を試します。
- 一時的に親機に戻すには電源投入前からプレーヤー起動まで本体ボタンを押したままにします。GPIO9 の判定は Linux のプレーヤー開始時です。U-Boot の読み込み中も押し続けてください。ボタンを離すまで再生操作には使いません。
- 管理画面で明示的に本体の Wi-Fi を選んで保存すると、保存済みの接続先を置き換えます。
- **本体に保存する Wi-Fi 認証情報は暗号化されません。** HTTP で操作するので信頼できる LAN だけで使用してください。診断用の UART は管理者シェルです。本体と USB の物理的な管理も必要です。

## ローカル検証用のビルド

既存の DSM-232 SDK 展開済み環境と Docker イメージを使用します。入力は modern/versions.json と modern/runtime/versions.json に固定しています。ソースと入力ハッシュはビルド時に検査します。

```sh
python3 modern/tests/check-remote-wifi.py -v
docker compose run --rm --no-deps build-modern-kernel bash -ec '
  mkdir -p runtime/media-xml-include
  cp -a /usr/include/libxml2 /usr/include/unicode runtime/media-xml-include/'
docker compose run --rm --no-deps build-usb-ts
docker compose run --rm --no-deps -e ROOTFS_PROFILE=media \
  -e DSM232_START_MODE=media -e BUILD_OUTPUT=/work/build-modern-remote \
  build-modern-kernel bash modern/build.sh
```

ビルド後は build-modern-remote/verification.json と uImage の SHA-256 を照合します。既存のゲーム版の NAND はそのまま残せます。通常起動先や保存済みの環境変数は変更しません。uImage を FAT32 のルートに PLAYER.UIM として置き、検証機の U-Boot コンソールで次を実行します。

```text
dcache on
run ledon
run show_logo
dcache off
usb start
fatload usb 0 04000000 PLAYER.UIM
iminfo 04000000
```

読み込みバイト数と CRC OK を確認した場合だけ `bootm 04000000` を実行します。電源を入れ直すと NAND の既存環境に戻ります。
