# One cascade of markers at the end of a query

## What was measured

A query at SF100 on two machines (2 x 24 partitions) spent about a quarter of its execution
after the last call of its last stage: 4.9 s of the 19.1 s that the 22 TPC-H queries execute
(2026-12-21; the execution of the timed run less the end of the last stage call of the run
with `/stageTimes`, so an approximation). Q02, with 14 stages, worked for 163 ms and then
took 500 ms more; Q13, with 4 stages, 14 ms more. The time follows the number of stages and
of partitions, not the rows.

It is the protocol that ends a pipeline. After the last row the start operator sends, one
after the other, three markers through every stage, each of which comes back from the sink
before the next goes out:

1. ending,
2. cleaning (every operator frees what it holds),
3. exiting (every operator tells the job that it is done and stops).

Where a stage sends to the next through a cast, every partition sends the marker to every
partition, and the operator that receives waits for all of them: 16 markers a stage on four
partitions, 2304 on 48. (Before the rows there are two more such cascades, start and trigger;
the end marker of the trigger runs behind the rows. They are not changed here.)

Two nodes of two partitions at SF1, Q02, 70 ms of execution: rows 34 ms, then 13 ms to the
start of the cleaning, 8 ms cleaning, 4 ms exiting.

## What is done

The pipeline of a query is tagged `<singleEnd>` by the weaver (`Weaver::vTags`); other
pipelines (DDL, load, the stages of the SQL compiler) keep the three cascades.

**One marker.** In a tagged job an operator that has dealt with the ending marker does at once
what the cleaning and exiting markers would have made it do (`op__singleEndFinish` in
`sen/op__defHandlers.sen`: its own handler of the cleaning marker, on a marker of its own
that goes no further, then the acknowledgement to the job, and its loop ends). The sink tells
the start operator that the pipeline has exited; the start operator no longer sends the
cleaning and the exiting marker. Switch: `/optimiser_off_single_end`.

**Not from stage to stage.** When the ending marker goes out, every operator has seen the end
of the rows and waits, so the order in which they stop does not matter. Stage 0 sends the
marker to stage 1, and the first operator of a node that gets it hands one marker to every
other operator of that node (`Pipeline::vEndAllOps`, the walk that the abort after the loss
of a node uses). An operator that gets it this way neither counts senders nor passes it on.
This needs stage 1 on all partitions, so that the marker reaches every node, and no operator
that runs as several tasks of a partition (`Pipeline::bDirectEnd`); otherwise the marker is
passed on as before. Switch: `/optimiser_off_direct_end`.

Why it is safe to stop at the ending marker: the sink asks for it only when the end marker,
which runs behind the rows through every operator, has reached it and no error, cancel or
low-memory marker has (`sink_EndMarker`). An error while rows are processed therefore still
takes the old path (erroring, cleaning, exiting through all stages), which is not changed.
Once the ending marker is out the start operator ignores a cancel (as before) and an error
or low-memory marker (new: it cannot send anything through operators that have stopped).

Not covered: an operator that fails inside its own cleanup after the ending marker. Before,
the error went through the remaining cascades; now the operators before it have stopped. No
test produces such a failure.

## Measured locally

Median of five, old protocol and new in turns, ms.

Two nodes of two partitions, SF1, the 22 queries: after the last stage call 276.0 to 103.3
(62.6% less), execution 1721 to 1609 (6.5% less). With the first step alone, on nine queries:
126.6 to 84.4 (a third less).

Two nodes of six partitions, SF0.1, eleven queries: after the last stage call 282.9 to 83.9
(70.4% less), execution 809.6 to 553.9 (31.6% less); Q02 135.1 to 64.7.

Rows of the 22 queries the same in the three modes on 2 x 2, 2 x 6 partitions and one node;
LIMIT, empty results, errors at run time and clients killed in a query behave as before; 96
statements in six sessions with the modes mixed; the regression list has no new failure
(`Regression/singleEnd.test` is new).

## Measuring it

`/phaseTimes` lines carry the clock of the stage times (`realtime`), and `/stageTimes` writes
`opClean` and `opAck` lines when an operator cleans up and when it acknowledges, so a query's
end can be laid out against its last stage call.

## Not measured yet

SF100 on two machines.
