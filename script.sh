#open_peer num
open_peer() {
	cd "peer$1"
	mkfifo "pipe$1"
	tail -f "pipe$1" | ./peer &
	cd ..
}

#run_cmd num cmd
run_cmd() {
	cd "peer$1"
	echo $2 >> "pipe$1"
	cd ..
}

#close_peer num
close_peer() {
	cd "peer$1"
	echo "EXIT" >> "pipe$1"
	rm "pipe$1"
	cd ..
}
#run peer 1
open_peer 1

#peer 1 runs create tracker
run_cmd 1 "CREATETRACKER test.txt"

#run peer 2
open_peer 2

#peer 2 runs create tracker
run_cmd 2 "CREATETRACKER test2.txt"

#after 30 seconds -> wait 30 seconds
sleep 30

#run peer 3-8
#peer 3-8 runs list
#peer 3-8 runs get 1
#peer 3-8 runs get 2
for i in {3..8}
do
	open_peer $i
	run_cmd $i "LIST"
	run_cmd $i "GET test.txt.track"
	run_cmd $i "GET test2.txt.track"
done

#after 1 minute 30 seconds -> wait 1 minute
sleep 60

#run peer 9-13
#peer 9-13 runs list
#peer 9-13 runs get 1
#peer 9-13 runs get 2
for i in {9..13}
do
	open_peer $i
	run_cmd $i "LIST"
	run_cmd $i "GET test.txt.track"
	run_cmd $i "GET test2.txt.track"
done

#peer 1 terminates
close_peer 1

#peer 2 terminates
close_peer 2

#wait 1 minute 30 seconds
sleep 90

#close remaining peers
for i in {3..13}
do
	close_peer $i
done
