#!/bin/sh
# opengate-fx3-hook
[ -x /usr/bin/opengated ] && /usr/bin/opengated --from-fserr </dev/null >/dev/null 2>&1 &

/usr/bin/btproperty.elf &

while :
do
    pidof btproperty.elf > /tmp_bt/bsa_s_pid
    
    invalid=`cat /tmp_bt/bsa_s_pid | grep -c "\s"`
    if [ "$invalid" = "0" ];
    then
        if [ -s /tmp_bt/bsa_s_pid ];
        then
            # echo "valid pid"
            break
        else
            # echo "pid file empty"
            # echo "pid file empty" > /log/TEST
	    :
        fi
    else
        # echo "invalid pid"
        # echo "invalid pid" > /log/TEST
        :
    fi
done
