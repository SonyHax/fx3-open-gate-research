#!/bin/sh
# opengate-fx3-hook
[ -x /usr/bin/opengated ] && /usr/bin/opengated --from-fserr </dev/null >/dev/null 2>&1 &

FSCK_THRESHOLD=0
DU="/bin/du"

if [ $# -ne 4 ]; then
    echo "$0: parameter error"
    exit 0
fi

if [ ! -e $DU ]; then
    echo "$0: $DU : not found"
    exit 0
fi

DIR=$1
CLUSTER_SIZE=$2
TOTAL=$3
FREE=$4
DU_CMD="$DU -s -x -B$CLUSTER_SIZE $DIR"

OUTPUT=`$DU_CMD`
RESULT=$?
if [ ! $RESULT = 0 ]; then
    echo "$0: $DU_CMD : failed($RESULT)"
    exit 0
fi

set -- $OUTPUT
USED=$(($1 - 1))
SUM=$(($USED + $FREE))
UNUSED=$(($TOTAL - $SUM))

if [ $UNUSED -le $FSCK_THRESHOLD ]; then
    exit 0
fi

echo "=== $DIR usage ==="
echo "  Total  : $TOTAL cluster(s)"
echo "  Free   : $FREE cluster(s)"
echo "  Used   : $USED cluster(s)"
echo "  Unused : $UNUSED cluster(s)"
echo "$DIR needs fsck."
exit 1
