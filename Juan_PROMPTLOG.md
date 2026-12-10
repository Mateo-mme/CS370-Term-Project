# Promptlog - Juan Gutierrez


## 1: Understanding the most recent additions and the next step

### Prompt
"Can you look through the project directory and walk me through the most recent additions and what the next step of the plan is"

### Claude's Response
Read Mateo's newest work and `tests/hw/RESULTS.md`, and pointed out a problem with the classifier. The provisional rule calls a clip a bird if at least 50 % of its frames have Sauvola fg_frac ≥ 0.04. On the Pi it called my hand a bird (HW-INV-3 D, 4th run) and missed a bird print that arrived late in the clip (HW-INV-3 C).

### Outcome
This set my goal: replace the single threshold with a classifier that can reject a hand and accept a late arrival, using only our own C code (no ML libraries or pretrained models).

## 2: Rejected plan 1

### Prompt
"Do not write or change code until I approve a plan. Read CLAUDE.md, src/classify.h/.c, … and the HW-FE-1 and HW-INV-3 entries in tests/hw/RESULTS.md, then explain how a clip currently gets its bird / no_bird verdict and where that rule fails. Then plan a replacement classifier that combines several image features …, uses the HC-SR04 trigger distance … to estimate the object's real size, with an image-only fallback …, keeps every threshold in cls_params with a comment on where its value came from, … uses only our own C code: no ML libraries, no pretrained model. Also tell me which clips to record on the Pi …"

### Claude's Response
Proposed a reasonable design with a few problems. The main one was the hand filter, `warm_frac`, which counted every colourful pixel with hue 0–60° as skin. A cardinal is red (hue about 0–10°), so our cardinal prints would have been rejected as hands. The plan also used a starting focal length (634 px) taken from the camera's spec sheet instead of our own data, and it planned to run checks on the Pi over SSH, while our soak was running on it.

### What I did
I rejected the plan and rescoped it. The new prompt required a skin filter that uses hue and saturation, and a rule not to invent any values.

### What I learned
The agent picked a plausible feature without checking it against our own positive examples, and it assumed access to hardware it did not have.

## 3: Finding a real bug from gcc output (pipeline.c)

### Prompt
"Here is the output of the gcc check on a linux lab machine." (pasted output), then "yes, do step 1b on juan/classifier"

### Claude's Response
My Mac can't build the project, so I ran gcc on a CS lab machine. `test_pipeline_pir` failed with garbage timestamps (140727270412925, then 420). Claude traced it to three lines in `src/pipeline.c` (235, 306, 307) that read `edge_ns` in the same function call that sets it. C doesn't define the order in which function arguments are evaluated: gcc on the lab machine read `edge_ns` first, while the Pi's compiler happened to call the function first.

### What I did
I had Claude fix it on my branch as its own small commit: call the function first, then read `edge_ns`. No tests changed, because the existing test already catches the bug. The lab machine had no libgpiod headers, so I built libgpiod v2 into `~/.local` to get the full `make check-flags` working. The result: all mock tests pass on my branch, while `test_pipeline_pir` still fails on `main` with garbage timestamps.

### What I learned
"Tests pass on one machine" isn't proof. A second compiler found a bug that had been on `main` since Phase 2. It is in the soak build too, but the Pi's logs show sensible timestamps, so it likely didn't affect the soak.

## 4: A failing test in Mateo's code, accepted as a baseline

### Prompt
"Accept test_feval as baseline and add the findings and the test_feval issue to the CLAUDE.md, go ahead and plan step 2."

### Claude's Response
Before I decided, Claude showed that `test_feval` (`in-use bytes before 4576 after 4816`) fails identically on `main`, valgrind finds no leak, the test isn't affected by my code, and it measures glibc's allocator totals.

### What I did
I accepted it as a known baseline instead of changing Mateo's test, because loosening it would weaken a test. I recorded the evidence in CLAUDE.md (`547052e`).

### What I learned
A test failing on my branch isn't automatically my bug. Comparing against `main` on the same machine settled it.

## 5: Reviewing across the ownership boundary

### Prompt
"Step 1 changes imgfeat.c, which is not my code; it is shared code from my partner. Keep every existing output identical, and list exactly what changed in imgfeat so I can ask Mateo to review it."

### Claude's Response
Gave an exact change list: two new constants, two new fields, one extra parameter on `pixel_sat` with its three call sites, and new lines in `region_details`, with CSV columns unchanged. The `cmp` check proved the existing outputs identical.

### What I did
I reported the `pipeline.c` bug and the `test_feval` result to him. We have not yet created a plan on what to change but we are now both aware. 

### What I learned
Changing a partner's code needs proof that nothing else changed, not just "tests pass".

## 7: Tests from real Pi data, and a bad check command

### Prompt
"I have committed step 2, show me the plan and explain the changes for step 3", then "go ahead and begin implementing step 3"

### Claude's Response
Wrote tests using the real per-frame values recorded on the Pi in RESULTS.md. For HW-INV-3 D's 4th run (my hand: 0.0278, 0.0548, 0.0819, 0.0822, 0.0812, 0.0805), even the strictest clip rule still says "bird". Claude also admitted that the check command it had given me, `grep -E 'error|warning'`, "was useless": every compile line contains `-Werror`, so it matched everything. It switched to `grep -E 'error:|warning:'`.

### What I did
I verified those values really are in RESULTS.md, then ran the corrected check on the lab machine: no errors or warnings, and every test ok except the accepted `test_feval` baseline.

### What I learned
The real data proves that a single brightness threshold can't reject a hand, so the skin, fill, aspect and size gates have to. Also, a check that always prints something proves nothing.
