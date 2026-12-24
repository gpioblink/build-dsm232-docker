# DSM-232 上で試す DSM-260 軽量版

元の DSM-260 ビルドから、展開用の一時ファイルシステム内の PC 向け MirrorOpSender.exe と MirrorOpSender.zip だけを除きます。カーネルソースと本体用プログラムは変更しません。メモリ使用量を減らすための試験版です。当時の OOM は旧イメージでも再現できておらず、根本原因は未確定です。

DSM-232 の FAT32 USB 直下に `DSM260.UIM` を配置します。U-Boot コンソールで次を実行します。

```text
dcache on
run ledon
run show_logo
dcache off
usb start
fatload usb 0 04000000 DSM260.UIM
iminfo 04000000
setenv bootargs root=/dev/ram0 console=ttyS0,115200 rdinit=/bin/sh init=/bin/sh
printenv bootargs
```

読み込み長が配布ファイルと一致し、CRC が OK で、上記の一時引数を確認した場合のみ `bootm 04000000` を実行します。UART シェルで起動を確認します。通常の初期化処理には別機種の NAND 更新処理が含まれます。設定の保存、通常の初期化、フラッシュへの書き込みは行わないでください。自動接続する Miracast 受信機の完成版ではありません。
