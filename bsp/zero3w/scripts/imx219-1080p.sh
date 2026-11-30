#!/bin/sh
set -eu

i=0
while [ ! -e /dev/media0 ] || [ ! -e /dev/video0 ]; do
    [ "$i" -lt 25 ] || exit 1
    sleep 0.2
    i=$((i + 1))
done

/usr/bin/media-ctl -d /dev/media0 --set-v4l2 '"m00_b_imx219 2-0010":0[fmt:SRGGB10_1X10/1920x1080]'
/usr/bin/media-ctl -d /dev/media0 --set-v4l2 '"rockchip-csi2-dphy0":0[fmt:SRGGB10_1X10/1920x1080]'
/usr/bin/media-ctl -d /dev/media0 --set-v4l2 '"rkisp-csi-subdev":0[fmt:SRGGB10_1X10/1920x1080]'
/usr/bin/media-ctl -d /dev/media0 --set-v4l2 '"rkisp-isp-subdev":0[fmt:SRGGB10_1X10/1920x1080 crop:(0,0)/1920x1080]'
/usr/bin/media-ctl -d /dev/media0 --set-v4l2 '"rkisp-isp-subdev":2[fmt:YUYV8_2X8/1920x1080 crop:(0,0)/1920x1080]'
/usr/bin/v4l2-ctl -d /dev/video0 --set-selection=target=crop,top=0,left=0,width=1920,height=1080
