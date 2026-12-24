# DSM-232 純正 SDK カーネル版プレーヤー

DSM-232 用 SDK 0.2 の Linux 2.6.32.45 と同じ SDK の OLCA31 ドライバーを使う、USB からの RAM 起動試験版です。起動時に純正 GUI、更新処理、Telnet、SSH は起動しません。UART には管理用シェルがあります。

このカーネルは古いため、管理用 HTTP は信頼できる閉域でだけ使用してください。USB に置く動画と画面操作については [プレーヤーの説明](../MEDIA-REMOTE.md) を参照してください。

## ビルド

[メディア用 rootfs の準備](../MEDIA-REMOTE.md#ローカル検証用のビルド) を先に実施します。元の DSM-232 GPL ソースを収録したコンテナ、ARM クロスビルド用コンテナ、展開済みの SDK rootfs が必要です。既存のものを使う場合は次のコマンドをリポジトリ直下で実行してください。

```sh
export MEDIA_ROOTFS="$PWD/build-modern-remote/rootfs"
export SDK_ROOTFS="$PWD/runtime/vendor-rootfs"
export OBJ="$(mktemp -d /dev/shm/dsm232-legacy.XXXXXX)"
export SDK_IMAGE=build-dsm232-docker-build-gpl-image:latest
export CC_IMAGE=dsm232-modern-builder:local
bash legacy/build.sh
cat "$OBJ/verification.json"
```

- 参照環境では SDK コンテナ 4dedebe9b238、ビルダー 074ef8f8ee74 と 3e5661a のメディア用 rootfs を使いました。SDK の ar6000.ko は 2.6.32.45-SDK-0.2 専用です。
- ビルドは作業ディレクトリにコピーしたランタイムソースだけにパッチを適用します。7.3 側のソースと rootfs は維持します。
- SDK の ARM GPIO ioctl、USB ブロックデバイスの sysfs 識別、SDK 0.2 の MTD 配置に対応しています。Linux 2.6.32 は MTD の offset 属性を持たないため、先行する NAND 区画の名前とサイズをすべて照合してから mtd14 を使います。
- ビルド時に設定保存・USB・再生制御のテストを実施します。出力の U-Boot CRC、カーネル、initrd、組み込まれた主要ファイルは legacy/verify.py で検査します。

## RAM 起動

`$OBJ/uImage` を FAT32 USB メモリ直下へ `LEGACY.UIM` としてコピーします。DSM-232 の U-Boot コンソールで次を順に実行します。

```text
dcache on
run ledon
run show_logo
dcache off
usb start
fatload usb 0 04000000 LEGACY.UIM
iminfo 04000000
setenv bootargs root=/dev/ram0 console=ttyS0,115200 rdinit=/init dsm232.wifi-save=1
printenv bootargs
```

読み込み長が verification.json と一致し、CRC が OK、bootargs が上記のとおりなら `bootm 04000000` を実行します。環境変数を保存しないでください。再起動すると元の起動先に戻ります。

- `dsm232.test-ap=1` は登録済み子機設定を無視して AP を試すための一時指定です。省略時は既存の NAND 設定を読み、起動時のボタン押下や子機への接続失敗で AP へ戻ります。
- 上記の例は `dsm232.wifi-save=1` を指定しているので、管理画面の保存操作で純正 NAND の runconfig/GPLAY.NET を更新します。パスワードは暗号化されません。読み取り専用で試す場合はこの引数を外します。
- AP は wlan1、チャンネル 6、WPA2-PSK、子機は wlan0 です。UART から /run/wifi.json、/tmp/legacy-wifi.log、/tmp/legacy-hostapd.log、/tmp/usb-media.log を確認できます。PIN とパスワードは公開しないでください。

## 互換性と検証方法

- SDK の hostapd は `rsn_pairwise` だけを指定すると TKIP を広告しました。`wpa_pairwise` にも CCMP を指定し、ビーコンと鍵交換時の RSN 情報の不一致を解消するため、この構成では WMM を無効にしています。PC の無線子機で WPA2-PSK、グループとペアワイズの両方が CCMP になることを確認します。
- 旧カーネルでは glibc の fstat が使用する AT_EMPTY_PATH の処理を補い、プレーヤーのコアダンプ制限には ARM の setrlimit システムコールを直接使います。
- AP 単独で試す場合は上記 bootargs の末尾に `dsm232.test-ap=1` を追加します。テレビに表示される G-Player から始まる SSID に接続し、ブラウザーで http://192.168.8.1/ を開いて画面の PIN を入力します。自動でブラウザーが開かない場合もこの URL を使います。
- 選曲を連打すると旧 SDK の再生処理が起動中に終了させられることがあります。最後の選曲から 850 ms 待ってから切り替え、起動中なら準備完了または起動後 5 秒まで待ちます。一時停止と再開はこの待ち時間の対象外です。
