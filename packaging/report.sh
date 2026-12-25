#!/bin/sh
# report.sh COMMAND...: run it for a workflow of GitHub. If it fails, the page of the run
# shows why, also to those who cannot read the log: first the errors, then the end.
"$@" > report.log 2>&1
status=$?
cat report.log
if [ $status -ne 0 ]; then
	{ grep -E 'error:|rror [0-9]|undefined reference|cannot find|\*\*\*|^[A-Za-z]*Error' report.log |
	      cut -c1-250 | tail -n 10
	  echo ...
	  tail -n 8 report.log | cut -c1-250
	} | tr -d '\r' | awk '{ gsub(/%/, "%25"); s = s $0 "%0A" } END { print "::error::" s }'
fi
exit $status
