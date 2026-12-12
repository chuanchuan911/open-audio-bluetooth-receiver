#!/bin/sh
FILES="OpenAudioBluetoothReceiver.cpp SettingsWindow.hpp DevicePopup.hpp"
COPYRIGHT_HOLDER="Open Audio Bluetooth Receiver Contributors"
PKG_NAME="OpenAudioBluetoothReceiver"

cd ..
xgettext -o translate/source/messages.pot --c++ --add-comments=/ --keyword=_ --keyword=C_:1c,2 \
  --copyright-holder="$COPYRIGHT_HOLDER" --package-name="$PKG_NAME" $FILES
