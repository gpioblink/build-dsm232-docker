# DSM-260 WFD 受信の切り分け用ツール

このディレクトリは実機検証の補助資料です。DSM260.UIM には含まれません。DSM-232 の NAND 更新を避けるため RAM.md の rdinit=/bin/sh init=/bin/sh を使います。rcS は起動しないでください。

受信アプリケーションの動作を単独で調べるため、通常の WPA2 AP 上で送信先を手動指定しています。送信 PC は 192.168.8.110/24、受信機は 192.168.8.1/24 で試験しました。保護されていない自作パターンの試験専用です。一般のスマートフォンの自動検出、HDCP、音声は検証対象外です。

## 送信 PC

FFmpeg と Python 3 が必要です。1080p30 は clock の代わりに fhd を使用します。

    sh clock.sh
    python3 clock.py --bind 192.168.8.110 --sink 192.168.8.1 --seconds 90

## 受信機

SDK 付属の ARM コンパイラで補助プログラムを作り、RAM 上の /tmp/relay に実行可能ファイルとして置きます。relay は更新や設定変更のサービスを起動せず、映像制御の FIFO を中継します。

    arm-none-linux-gnueabi-gcc -std=gnu99 -march=armv6 -mfloat-abi=soft -Wall -Wextra -Werror -Os -s relay.c -o relay

以下は proc・sysfs・mdev・lo と OLCA32 の通常 AP の準備が完了し、HDMI 接続と PC への通信が確認できた状態からの手順です。最初に共有メモリとセマフォを準備するため simpleGUI を起動します。

    cd /cavium
    . ./setpath.sh
    export HOME=/cavium
    /tmp/relay --plugged >/tmp/relay.log 2>&1 &
    sleep 1
    mkfifo simplegui_to_nethd_pipe
    cat simplegui_to_nethd_pipe >/tmp/gui.out &
    ./simpleGUI --disable_directfb >/tmp/gui.log 2>&1 &
    sleep 3

set-viewport.sh を受信機の /tmp に置き、送信 PC が接続待ちになったら次の手順を実行します。スクリプトが失敗したら RTSP を開始せずに停止してください。

    echo 'set controlMsgs 6' >nethd_to_avdp_pipe
    ./bin/avDataPath --donot_config_tvout >/tmp/av.log 2>&1 &
    av=$!
    sleep 2
    sh /tmp/set-viewport.sh
    ./wfd_rtsp client 192.168.8.110 7236 >/tmp/wfd.log 2>&1 &
    rtsp=$!
    sleep 2
    echo 'command,cavmhpd,plugged' >nethd_to_wfd_pipe
    sleep 1
    echo 'DATAFLOW VALUE=START ' >nethd_to_wfd_pipe
    sleep 4
    echo 'set APPLICATION_WAITS_FOR_IDR 0' >nethd_to_avdp_pipe
    echo 'set avSync 0' >nethd_to_avdp_pipe

停止時はこのシェルで起動した受信プロセスを終了し、別の入力解像度を試すときは送信 PC の待ち受けと受信プロセスを再起動します。切断に伴い送信 PC 側には sink disconnected と表示される場合があります。

    kill "$rtsp"
    sleep 1
    echo 'set start_dst 0' >nethd_to_avdp_pipe
    sleep 2
    kill "$av"

この試験では simpleGUI の通知をファイルに記録するだけなので、avDataPath に出力モードが伝わりません。入力サイズや EDID の希望値によらず、OUTIF1 の実際の 1280×720（総画素 1650×750）に合わせて受信開始前に tv_resolution 5 を送ります。720p30 と 1080p30 の入力で確認しました。HDMI 出力は 720p60 です。他の出力タイミングは対象外です。再生中のモード変更や長時間の安定性、一般の Miracast 端末との相互接続は未確認です。
