# REFLECTION - Juan Gutierrez

## How the project went
I began implementing my code later than I had planned, due to this my partner built most of the foundational system himself(camera, sensor, supervisor, soak tooling). My part was the classifier. The shipped ruler called a clip a bird if half its frames had enough foreground, and on the Pi it called my hand a bird. Because we were in the middle of our 48 hour soak, I created a seperate branch on github called juan/classifier in order to implement my mulit-feature classifier. This work was post-freeze work: per-frame gates for shape, skin colour and real size, plus a clip rule that accepts a late arrival. It is unit-tested but not calibrated, because we ran out of time to record labelled clips. If I did it again, I would definately begin my implementation much sooner giving me enough time to calibrate, improve and implement the classifier. Despite this, I was able to learn so much from reading and understanding the code from my partner and the implemntation that I made on top of his work.

## Where claude was the most reliable
**Turning real test output into a diagnosis.** When I passed the gcc results from a lab machine to claude it found that three lines in `pipeline.c` read `edge_ns` in the same call that sets it, explained why the Pi's compiler hid the bug, and proved it by running the same test on `main`.
**Checking its work againts evidence** it used recorded values on the PI in RESULTS.md as test cases, in order to compare my version to the current version of the classifier.
**Listening to hard restraints** When claude is told to not do something it wont do it, giving it hard restraints seems to be a great way to strictly manage what you want it to do.

## Where claude was the least relaible
**Assuming privaledges it did not have** Although claude is great at following hard restraints, if none are given to it, it will assume that it has all the privledges without asking. I caught this during my planning step for the classifier, it kept wanting to ssh into the Pi in order to make tests and get results.
**Picking plausible values without checking our data** During the planning phase at first it took a focal length from the camera's spec sheet, and chose a skin filter. This chosen filter would have mistaken our cardinal tests as hands.

## A bug it introduced that I caught
Claude's clip-rule plan set the new parameters "open by default" with `k=1`. That sounds neutral, but it isn't: with k=1, a single frame above the foreground threshold would make a whole clip a bird, so the new classifier would be **less strict** than the rule we shipped, and the hand problem would get worse. I caught it reading the plan, before any code was written. I made it copy the old rule's defaults (`min_share` 0.5, `min_frames` 2) and add a test (`test_multi_never_more_permissive`) proving the new classifier with defaults gives exactly the same verdicts as the old rule on every existing test vector and on the real HW-INV-3 D values.
