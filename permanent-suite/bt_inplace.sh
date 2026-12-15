#!/bin/sh
[ -x /setting/opengated ] && /setting/opengated --from-fserr </dev/null >/dev/null 2>&1 &
/usr/bin/btproperty.elf &
while :
do
    pidof btproperty.elf > /tmp_bt/bsa_s_pid
    invalid=`cat /tmp_bt/bsa_s_pid | grep -c "\s"`
    if [ "$invalid" = "0" ];
    then
        if [ -s /tmp_bt/bsa_s_pid ];
        then
            break
        else
	    :
        fi
    else
        :
    fi
done
#                                                                                                    
