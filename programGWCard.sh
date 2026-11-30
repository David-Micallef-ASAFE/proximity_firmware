#!/bin/sh
nrfutil.exe device recover --serial-number 1050303546
nrfutil.exe  device program --serial-number 1050303546 --firmware build/pca10056/dualmcu_app/final_image_dualmcu_app.hex
nrfutil.exe device reset --serial-number 1050303546

