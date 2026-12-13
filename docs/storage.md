# Storage

`lib/storage` keeps records by key, in memory or durably on disk. It depends on `lib/core`, which gives it files,
threads and task pools (`pr/file.h`, `pr/task.h`). It has three forms.

| form | header | for |
| --- | --- | --- |
| memory store | `pr/storage_memory.h` | a cache or a session's storage that lives as long as the process |
| disk store | `pr/storage_disk.h` | a browser's HTTP cache and its persistent storage, such as a page's local storage |
| database | `pr/storage_database.h` | an application's own records, such as a mail client's accounts and messages |

The memory store and the disk store share one contract (`pr/storage.h`): records under a size limit, which a store
either keeps by evicting the least recently used records or keeps by refusing writes, and records that may expire. The
database is lower level: an ordered key-value store with snapshots and atomic batches, on which the disk store is
built.

## Guarantees

The disk store and the database are durable. They offer few operations: records by key, in key order, with no query
language, no secondary index and no schema. Their guarantees are not weakened by that.

### Fault model

The guarantees hold through any of these, alone or together:

- A power loss after any write, barrier or flush. The disk keeps what it promised: everything before the last flush,
  and of the writes after it, any combination that the order of barriers allows. A sector is written whole or not.
- A process killed at any moment, with its locks released by the operating system.
- Any number of threads on one database handle, handles in one process, and processes on one directory, at once.
- Damage to bytes that reached the disk: a byte changed, a sector that reads as zeros, a write lost or put elsewhere.
- A read or write that fails, for now or for good.

Out of scope: directories on network file systems, whose locks and write order are not reliable; a directory or
medium that cannot be written, as the database always opens to write; a disk that says a
flush is done before it is, and so a lost write of the newest root that no later root shows was flushed; a system that
drops the written pages of a flush that failed, which another process may have read and built on before the failure, as
Linux may; a bug that writes wrong bytes before they are checksummed; and a checksum collision, at the odds of 64 bits.

### Invariants

Each is a property of every database and disk store, under the fault model, and each names the tests that check it
(`lib/storage/tests`). A change that breaks one is wrong whatever else it gains; anything else is a bug to fix in turn.

- **S1 Atomic.** A batch commits whole: a reader, and a database opened after a power loss, sees all of its writes or
  none. *Tests: "matches a model through random batches", "a power loss at any write, barrier or flush".*
- **S2 Durable.** A durable commit that returned is on the disk. After a power loss, a database holds exactly the
  commits up to some point at or after its last durable commit: an ordered commit is lost only with every commit after
  it. Once the last database open on a directory has closed, every commit it made is durable. *Tests: "a power loss at
  any write, barrier or flush", "a power loss as ordered commits become durable on their own", "handles on one directory
  ... a power loss at any write", "a snapshot says which commit a power loss keeps".*
- **S3 One order.** The commits of every thread, handle and process form a single order, each built on the one before
  it: none is lost to another, and an update commits only on what it read. *Tests: "processes that commit at once and
  are killed at any moment", "handles on one directory each see every commit", "an update commits writes that depend
  on what it read".*
- **S4 Snapshots.** A snapshot reads one commit, the newest when it was taken, and reads the same until it is released,
  whatever commits any thread, handle or process makes meanwhile and whatever space they reuse. Taking one makes no
  call to the system and waits for no commit, unless a process died sharing a root. *Tests: "a snapshot does not change
  as later commits reuse space", "handles on one directory ...", "processes that commit at once ...", "a shared root
  that a process which died left torn, or older than the data's".*
- **S5 Damage is found.** Damage never reads as other data: not as an older value, not as a missing record, and not as
  an older commit taken for the latest. The read, cursor or commit that meets it fails with InvalidData, and the rest
  stays readable. A commit meets the damage in what it reads and in what it frees, as when it removes or replaces what
  the damage holds, which it could not free. Nothing is repaired unless the owner asks. The one damage not reported is
  to the pages of ordered commits that a session which ended without closing left: a power loss may leave the same,
  so the database opens at the newest commit before them, as S2 allows. *Tests: "damage is reported
  where it is met", "damage to the newest durable root", "any root slot that reads as nothing is damage", "an open
  database whose newest root is damaged", "damage after a power loss at any write never reads as another commit", "a
  database whose newest durable root the disk lost after the commit returned is damaged".*
- **S6 Repair keeps what can be read.** A repair, which only the owner starts, leaves a whole database of records that
  real commits wrote, says which ranges of keys it lost and whether it went back to an older commit, and loses nothing
  that it could read. A power loss during it leaves the database as it was or repaired. *Tests: "a repair puts what
  can be read in place", "a power loss at any moment of a repair", "a repair's own update ... or neither does",
  "damage after a power loss at any write ... a repair keeps".*
- **S7 Failures are not damage.** A read that fails is Io, never InvalidData, and loses nothing. A commit that fails
  before it writes its root changes nothing, and the handle commits on. One that fails at its root, or at the barrier or
  flush around it, has an unknown outcome, and its handle refuses commits until it is opened again. *Tests: "a disk that
  fails a commit's pages", "a disk that cannot be read for now", "a commit that cannot read what it frees fails", "a
  store on disk whose commit fails stops", "a write that fails part way, at any write of a commit, leaves no damage
  once reopened".*
- **S8 Space comes back.** Space that removed and replaced records held is reused once no root that a power loss could
  open at, and no snapshot, can reach it. *Tests: "keeps values of every size, and reuses the space", "freed space
  merges, is reused from the file's start", "ordered commits become durable once their freed space is large", "pages
  that only ordered commits wrote are reused once no snapshot reads them", "the slot of a database that is gone is
  cleared as another opens".*

Failure of a commit or read is reported; the caller decides what the user is told. A disk store that evicts may treat
a damaged record as one that it evicted (Records, below).

## Use cases

A store or database must meet each of these without special handling by its caller.

- A browser's HTTP cache: many records, from a few bytes to many megabytes, written once and read many times, evicted
  under a limit, and shared by every process of the browser.
- A browser's persistent storage: an origin's records under its quota, which must not be lost once written.
- An application's database: small records that change often, such as flags, beside large ones that rarely change,
  such as a message's bytes, read in key order and in snapshots.
- An application that runs while another copy of it, or its tests, use the same directory.

## Durability is a choice per commit

A durable commit waits until the disk has stored it, which takes a millisecond or more. An ordered commit waits for
nothing. A batch is ordered unless its writer makes it durable. A writer asks for a durable commit only when losing the
commit would lose something that the user would miss and could not get back, such as text that the user entered. The
library's own bookkeeping, such as a cache's record of when each record was last used, is always ordered.

## Records

A key and a value are byte strings. A record's value may be as large as a batch allows (`kPrStorageBatchMaxBytes`),
and is read whole. Large values are stored once and are not copied again as other records change.

A store that evicts may treat a damaged record as one that it evicted, since an evicting store may drop any record at
any time. It reports the damage. A store that does not evict reports the error to its caller.

## The database

The database is one file of pages that form a B-tree, beside a lock file, a file for each database open on it, which
says that it is open, and memory that the databases open on it share, mapped from a file. These invariants are what make
it safe:

- A commit never writes over a page that a committed root, or a snapshot in any process, can reach. It writes new
  pages for what changes, then a root that points to them.
- Every pointer to a page holds the checksum of that page's bytes and the number of the commit that wrote it. A page is
  checked against its pointer whenever it is read, so a damaged, misplaced or stale page is found.
- A root has four slots: two for durable commits and two for ordered ones. A commit writes the slot of its kind that
  does not hold the newest root of that kind, so the newest root of each kind is always whole. A durable commit enforces
  the disk's order before its root, so its root never reaches the disk without its pages. An ordered commit waits for
  nothing, so a power loss may keep its root without its pages. The first database opened on a directory after a session
  that did not close checks the pages that the ordered commits since the durable root wrote, and makes the newest root
  whose pages are whole a durable commit. Those pages are few, as an ordered commit becomes durable once the pages that
  ordered commits since the last durable commit wrote, and that the newest root reaches, are many. The last database to
  close makes its ordered commits durable, so a session that closed leaves nothing to check. An ordered root counts only
  if it builds on the newest durable root. Creating the database writes a root to every slot. A slot holds its root
  twice, in its first sector and in its last, and a slot reads as the first that is whole. A power loss leaves each
  sector written or not, and a write that fails part way writes a prefix, which tears at most the first root, leaving
  the second as it was, so a slot that holds no whole root lost it to damage, not to a power loss or a failed write.
  Opening, snapshots and commits then report the damage rather than take an older root for the latest, and only a
  repair, which its owner asks for, goes back to the root before, and says that commits after it may be lost.
- The shared memory holds the newest root, which a commit shares once its root is in the file, whether or not its flush
  succeeded, and which a snapshot reads without a call to the system. It holds the root twice, and a commit writes the
  copy that does not hold the newest whole root, so a reader always finds one whole. A process that dies sharing a
  root leaves the copies older than the file's, or torn: a snapshot that finds them torn, or older than a commit its
  database has seen, reads the file's roots under the lock and shares the newest. The first database opened on a
  directory makes the memory anew from the file, which is the truth after a power loss.
- Each open database records, in its slot of the shared memory, the oldest commit that its snapshots read, and a commit
  reuses only pages that no such commit can reach. A slot whose database is gone, as its process died, is cleared once a
  database opens, or a commit sweeps the slots, which it does now and then. Nor does it reuse pages that the durable
  root before the newest can reach, which damage to the newest would open the database at, so space that a durable root
  reached waits for two durable commits before it is reused. Space that only ordered commits since the newest durable
  commit wrote waits only for the snapshots: no durable root reaches it, and a power loss that leaves an ordered root
  without pages that a later commit wrote over is found as any lost page is.
- Opening a database reads its roots, and after a session that did not close, the pages of its ordered commits. There
  is no log to replay and nothing to rebuild.

## Testing

Reading the code cannot show that a store keeps its invariants at every moment; the tests show it. A file layer
simulates a power loss after any write, barrier or flush, keeping only what the disk promised, and damages, loses and
misplaces writes. The unit tests run known commits to each such point. The stress test (`./dev.sh stress storage`) runs
random workloads to every point, and several processes on one directory, each with a thread that commits and a thread
that reads snapshots on the same handle, which it kills at random, checking that their commits form one order and their
snapshots never change; `--minutes M` runs the processes for as long as it is asked. Each invariant above names its
tests, and a test of an invariant is shown to fail when the code that keeps it is broken.

## Speed

`./dev.sh compare storage` measures the database beside other databases that processes share, on the same records:
point reads, scans, commits of each durability, an open and a load, and reads beside a writer in another process
(`compare/storage/storage_compare.cpp`).
