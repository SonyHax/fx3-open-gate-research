#!/bin/sh
# opengate-fx3-hook
[ -x /usr/bin/opengated ] && /usr/bin/opengated --from-fserr </dev/null >/dev/null 2>&1 &

RES="1"

/usr/bin/ssh-keygen -lf /tmp_network/ssh/ssh_host_ecdsa_key > /tmp_network/ssh/tmp_finger_print

if [ "$?" == "0" ]; then
  RES="0"
fi

exit "$RES"
