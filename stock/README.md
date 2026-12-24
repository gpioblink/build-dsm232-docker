# DSM-232 純正 SDK カーネル版 USB プレーヤー

DSM-232 の GPL SDK にある `buildgpl.sh kernel` をそのまま実行し、生成した zImage にプレーヤーの initramfs を添えて RAM 起動します。SDK 自身が組み込むボード用変更を保持し、プロジェクト独自のカーネル修正は加えません。ビルドごとに SDK が出力した uImage のペイロード、再梱包したカーネルの zImage、設定の一致を確認します。工場出荷時の NAND から抜き出したファイルとの同一性は未確認です。

## 使い方

FAT32 の USB メモリ直下に uImage を `STOCK.UIM` としてコピーし、動画ファイルも保存します。U-Boot から次を順に実行します。

```text
dcache on
run ledon
run show_logo
dcache off
usb start
fatload usb 0 04000000 STOCK.UIM
iminfo 04000000
setenv bootargs root=/dev/ram0 console=ttyS0,115200 rdinit=/init dsm232.wifi-save=1
printenv bootargs
```

読み込み長が verification.json の bytes に一致し、CRC が OK、起動引数を確認できたら `bootm 04000000` を実行します。環境変数は保存しないでください。通常の再起動で NAND の既存環境に戻ります。

[動画の操作とネットワーク設定](../MEDIA-REMOTE.md)を参照してください。上の `dsm232.wifi-save=1` により、管理画面から保存すると純正 NAND の runconfig/GPLAY.NET を更新できます。Wi-Fi 設定は平文です。読み取りだけ試す場合はこの引数を外し、保存済みの接続先を無視して AP モードを試す場合は `dsm232.test-ap=1` を追加します。古い SDK カーネルと HTTP を使うため、信頼できる閉域だけで使ってください。UART シェルには管理者権限があります。

## ビルド

Linux 7.3 のメディア用ビルドで、動画再生に必要な SDK ライブラリとユーザーランドの雛形を先に生成します。この工程の Linux 7.3 カーネルは最終イメージに入りません。Docker、cpio、patch と、展開済みの SDK rootfs が必要です。

```sh
export MEDIA_ROOTFS="$PWD/build-modern-remote/rootfs"
export SDK_ROOTFS="$PWD/runtime/vendor-rootfs"
export OBJ="$(mktemp -d /dev/shm/dsm232-stock.XXXXXX)"
export SDK_IMAGE=dsm232-vendor-runtime-builder:local
export CC_IMAGE=dsm232-modern-builder:local
bash stock/build.sh
docker run --rm --network none -v "$OBJ:/obj:ro" -v "$PWD:/src:ro" dsm232-runtime-checker:local bash /src/stock/smoke.sh
python3 stock/verify.py "$OBJ"
```

- SDK の GCC 4.4.1 と libc で BusyBox、env、プレーヤー、管理 HTTP サーバーを静的リンクします。これで旧カーネルの fstat64 を直接使えます。古いヘッダーと libc がサポートしない BusyBox の CAN 拡張、seedrng、nsenter、sync の追加フラグを外しました。
- 設定読み出しとディレクトリ列挙は ARM1176 QEMU でテストします。テスト用の疑似デバイスはコンテナ内の一時ディレクトリに作ります。
- 最終 RAM イメージは `$OBJ/uImage` です。`$OBJ/sdk-uImage` は比較用で、動画プレーヤーを含みません。
- SDK の静的ツールは _FILE_OFFSET_BITS=64 でビルドします。ARM1176 QEMU で 2,684,702,939 バイトのスパースファイルを含む 13 本の列挙、lstat と fstat によるサイズ取得を検査します。デコーダでの再生可否はこの試験の対象外です。
