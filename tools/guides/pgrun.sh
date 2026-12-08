#!/bin/bash
# pgrun.sh <slug> <workdir> <中文标题> <out.txt>  : translate all pages with both keys in parallel, retry bad ones, assemble
H="$(dirname "$0")"; slug=$1; W=$2
ids=$(ls $W/src | sed 's/c\(..\).txt/\1/')
a=$(echo "$ids" | awk 'NR%2==1'); b=$(echo "$ids" | awk 'NR%2==0')
python -I $H/pgtrans.py $W 1 $a > $W/t1.txt 2>&1 & python -I $H/pgtrans.py $W 2 $b > $W/t2.txt 2>&1; wait
for r in 1 2; do
  bad=$(python -I -c "
import re,os
W='$W'
for f in sorted(os.listdir(W+'/zh')):
    t=open(W+'/zh/'+f,encoding='utf8').read()
    if len(re.findall(r'[\u4e00-\u9fff]',t))<len(re.findall(r'[A-Za-z]',t))*0.15: print(f[1:3]); os.remove(W+'/zh/'+f)
")
  [ -z "$bad" ] && break
  python -I $H/pgtrans.py $W $r $bad > /dev/null 2>&1
done
python -I $H/pgasm.py $W $slug "$3" "$4"
