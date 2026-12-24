# DSM-232 上で試す DSM-260 オリジナル SDK 版

DSM-260 の GPL SDK をそのままビルドします。PC 向け配布ファイルを含めて保持し、SDK の flashfs.img から U-Boot 用イメージを切り出して長さ、配置、CRC を検査します。カーネルと本体用アプリケーションは変更しません。過去のメモリ不足の原因は未確定です。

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
