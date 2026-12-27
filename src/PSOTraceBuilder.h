/* Copyright (C) 2014-2017 Carl Leonardsson
 *
 * This file is part of Nidhugg.
 *
 * Nidhugg is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Nidhugg is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see
 * <http://www.gnu.org/licenses/>.
 */

#include <config.h>
#ifndef __PSO_TRACE_BUILDER_H__
#define __PSO_TRACE_BUILDER_H__

#include "TSOPSOTraceBuilder.h"
#include "Option.h"
#include "SymEv.h"
#include "VClock.h"
#include "WakeupTrees.h"

#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/container/flat_map.hpp>

typedef llvm::SmallVector<SymEv,1> sym_ty;

class PSOTraceBuilder : public TSOPSOTraceBuilder{
public:
  PSOTraceBuilder(const Configuration &conf = Configuration::default_conf);
  ~PSOTraceBuilder() override;
  bool schedule(int *proc, int *aux, int *alt, bool *dryrun) override;
  void refuse_schedule() override;
  void mark_available(int proc, int aux = -1) override;
  void mark_unavailable(int proc, int aux = -1) override;
  void cancel_replay() override;
  bool is_replaying() const override;
  void metadata(const llvm::MDNode *md) override;
  bool sleepset_is_empty() const override;
  bool await_blocked() const override { return blocked_awaits.size(); }
  bool check_for_cycles() override;
  Trace *get_trace() const override;
  bool reset() override;
  IID<CPid> get_iid() const override;

  void debug_print() const  override;

  NODISCARD bool spawn() override;
  NODISCARD bool store(const SymData &ml) override;
  NODISCARD bool atomic_store(const SymData &ml) override;
  NODISCARD bool atomic_rmw(const SymData &ml, RmwAction action) override;
  NODISCARD bool xchg_await(const SymData &ml, AwaitCond cond) override;
  NODISCARD bool xchg_await_fail(const SymData &ml, AwaitCond cond) override;

  NODISCARD bool compare_exchange
  (const SymData &sd, const SymData::block_type expected, bool success)
      override;
  NODISCARD bool load(const SymAddrSize &ml) override;
  NODISCARD bool load_await(const SymAddrSize &ml, AwaitCond cond) override;
  NODISCARD bool load_await_fail(const SymAddrSize &ml, AwaitCond cond)
    override;
  NODISCARD bool full_memory_conflict() override;
  NODISCARD bool fence() override;
  NODISCARD bool thread_exit() override;
  NODISCARD bool join(int tgt_proc) override;
  NODISCARD bool mutex_lock(const SymAddrSize &ml) override;
  NODISCARD bool mutex_lock_fail(const SymAddrSize &ml) override;
  NODISCARD bool mutex_trylock(const SymAddrSize &ml) override;
  NODISCARD bool mutex_unlock(const SymAddrSize &ml) override;
  NODISCARD bool mutex_init(const SymAddrSize &ml) override;
  NODISCARD bool mutex_destroy(const SymAddrSize &ml) override;
  NODISCARD bool cond_init(const SymAddrSize &ml) override;
  NODISCARD bool cond_signal(const SymAddrSize &ml) override;
  NODISCARD bool cond_broadcast(const SymAddrSize &ml) override;
  NODISCARD bool cond_wait(const SymAddrSize &cond_ml,
                           const SymAddrSize &mutex_ml) override;
  NODISCARD bool cond_awake(const SymAddrSize &cond_ml,
                            const SymAddrSize &mutex_ml) override;
  int cond_destroy(const SymAddrSize &ml) override;
  NODISCARD bool register_alternatives(int alt_count) override;
  long double estimate_trace_count() const override;

protected:
  /* An identifier for a thread. An index into this->threads.
   */
  typedef int IPid;
  using iid_map_t = std::map<std::pair<int,int>, int>;

  /* An Access is a pair (tp,ml) representing an access to
   * memory. Accesses come in two varieties:
   *
   * (W_ALL_MEMORY,0) is considered as a store access to all memory.
   *
   * (tp,ml) with tp in {R,W}, is a Read or Write access to the byte
   * indicated by the pointer ml.
   */
  class Access{
  public:
    /* The type of memory access. */
    enum Type {R, W, W_ALL_MEMORY, NA} type;
    /* The accessed byte. */
    SymAddr ml;
    bool operator<(const Access &a) const{
      return type < a.type || (type == a.type && ml < a.ml);
    }
    bool operator==(const Access &a) const{
      return type == a.type && (type == NA || ml == a.ml);
    }
    Access() : type(NA), ml(SymMBlock::Global(0),0) {}
    Access(Type t, SymAddr m) : type(t), ml(m) {}
  };

  /* A byte of a store pending in a store buffer. */
  class PendingStoreByte{
  public:
    PendingStoreByte(const SymAddrSize &ml, unsigned store_event,
                     int seq, const llvm::MDNode *md)
      : ml(ml), store_event(store_event), seq(seq), last_rowe(-1), md(md) {}
    /* The memory location that is being written to. */
    SymAddrSize ml;
    /* The index into prefix of the store event that produced this store
     * buffer entry.
     */
    unsigned store_event;
    /* Sequence number to assign to the next buffered submission store
     * made by this thread.
     *
     * Used to pass and record it on update events of auxiliary threads.
     */
    int seq;
    /* An index into prefix to the event of the last load that fetched
     * its value from this store buffer entry by Read-Own-Write-Early.
     *
     * Has the value -1 if there has been no such load.
     */
    int last_rowe;
    /* "dbg" metadata for the store which produced this store buffer
     * entry.
     */
    const llvm::MDNode *md;
  };

  /* Various information about a thread in the current execution.
   */
  class Thread{
  public:
    Thread(int proc, const CPid &cpid, int spawn_event, IPid parent)
      : proc(proc), cpid(cpid), available(true), spawn_event(spawn_event), parent(parent),
        store_seq(0), sleeping(false), sleep_full_memory_conflict(false), sleep_sym(nullptr) {}
    /* The process number used to communicate process identities with
     * the interpreter. For auxiliary threads, proc is the process
     * number of the corresponding real thread.
     */
    int proc;
    CPid cpid;
    /* Is the thread available for scheduling? */
    bool available;
    /* The index of the spawn event that created this thread, or -1 if
     * this is the main thread or one of its auxiliaries.
     */
    int spawn_event;
    /* The IPid of the parent thread of this thread. "Parent" is here
     * interpreted in the same way as in the context of CPids.
     */
    IPid parent;
    /* Sequence number to assign to the next buffered submission store
     * made by this thread. We use it to match with its corresponding
     * update and any buffer forwarded loads (ROWE).
     *
     * Only used on real threads (unused on auxiliary threads).
     */
    int store_seq;
    /* Indices in prefix of the events of this process.
     */
    std::vector<unsigned> event_indices;
    /* aux_to_byte and byte_to_aux provide the mapping between
     * auxiliary thread indices and the first byte in the memory
     * locations for which that auxiliary thread is responsible.
     */
    std::vector<SymAddr> aux_to_byte;
    std::map<SymAddr,int> byte_to_aux;
    /* For each auxiliary thread i of this thread, aux_to_ipid[i] is
     * the corresponding IPid.
     */
    std::vector<IPid> aux_to_ipid;
    /* Each pending store s is split into PendingStoreBytes (see
     * above) and ordered into store buffers. For each byte b in
     * memory, store_buffers[b] contains precisely all
     * PendingStoreBytes of pending stores to that byte. The entries
     * in store_buffers[b] are ordered such that newer entries are
     * further to the back.
     *
     * The store buffer is kept in the Thread object for the real
     * thread, not for the auxiliary.
     */
    std::map<SymAddr,std::vector<PendingStoreByte> > store_buffers;
    /* True iff this thread is currently in the sleep set. */
    bool sleeping;
    /* sleep_accesses_r is the set of bytes that will be read by the
     * next event to be executed by this thread (as determined by dry
     * running).
     *
     * Empty if !sleeping.
     */
    VecSet<SymAddr> sleep_accesses_r;
    /* sleep_accesses_w is the set of bytes that will be written by
     * the next event to be executed by this thread (as determined by
     * dry running).
     *
     * Empty if !sleeping.
     */
    VecSet<SymAddr> sleep_accesses_w;
    /* sleep_full_memory_conflict is set when the next event to be
     * executed by this thread will be a full memory conflict (as
     * determined by dry running).
     */
    bool sleep_full_memory_conflict;
    /* sleep_sym is the set of globally visible actions that the next
     * event to be executed by this thread will do (as determined by
     * dry running).
     *
     * NULL if !sleeping.
     */
    sym_ty *sleep_sym;

    /* The iid-index of the last event of this thread, or 0 if it has not
     * executed any events yet.
     */
    int last_event_index() const { return event_indices.size(); }

    bool all_buffers_empty() const{
#ifndef NDEBUG
      /* Empty buffers should be removed from store_buffers. */
      for(auto it = store_buffers.begin(); it != store_buffers.end(); ++it){
        assert(it->second.size());
      }
#endif
      return store_buffers.empty();
    }
  };
  /* The threads in the current execution, in the order they were
   * created.
   */
  std::vector<Thread> threads;
  /* A map from the process numbers used in communication with the
   * interpreter to IPids.
   */
  std::vector<IPid> proc_to_ipid;
  /* The CPids of threads in the current execution. */
  CPidSystem CPS;
  /* The set sleepers contains precisely the IPids p such that
   * threads[p].sleeping is true.
   */
  VecSet<IPid> sleepers;
  /* The set available_threads contains precisely the IPids p such
   * that threads[p].cpid.is_auxiliary is false and
   * threads[p].available is true.
   */
  VecSet<IPid> available_threads;
  /* The set available_auxs contains precisely the IPids p such that
   * threads[p].cpid.is_auxiliary is true and threads[p].available is
   * true.
   */
  VecSet<IPid> available_auxs;

  /* A ByteInfo object contains information about one byte in
   * memory. In particular, it recalls which events have recently
   * accessed that byte.
   */
  class ByteInfo{
  public:
    ByteInfo() : last_update(-1), last_update_ml({SymMBlock::Global(0),0},1) {}
    /* An index into prefix, to the latest update that accessed this
     * byte. last_update == -1 if there has been no update to this
     * byte.
     */
    int last_update;
    /* The complete memory location (possibly multiple bytes) that was
     * accessed by the last update. Undefined if there has been no
     * update to this byte.
     */
    SymAddrSize last_update_ml;
    /* Set of events that updated this byte since it was last read.
     * Represented as a map from pid to index since at most one event
     * per process may be in the set.
     *
     * Either contains last_update or is empty.
     */
    boost::container::flat_map<IPid,unsigned> unordered_updates;
    /* The set of events that is ordered before the current set of
     * unordered updates. */
    VecSet<int> before_unordered;
    /* last_read[tid] is the index in prefix of the latest (visible)
     * read of the thread with IPid tid to this memory location, or -1
     * if thread tid has not read this memory location.
     *
     * last_read_t is simply a wrapper around a vector, which expands
     * the vector as necessary to accommodate accesses through
     * operator[].
     */
    struct last_read_t {
      std::vector<int> v;
      int operator[](int i) const { return (i < int(v.size()) ? v[i] : -1); }
      int &operator[](int i) {
        if(int(v.size()) <= i){
          v.resize(i+1,-1);
        }
        return v[i];
      }
      std::vector<int>::iterator begin() { return v.begin(); }
      std::vector<int>::const_iterator begin() const { return v.begin(); }
      std::vector<int>::iterator end() { return v.end(); }
      std::vector<int>::const_iterator end() const { return v.end(); }
    } last_read;
  };
  std::map<SymAddr,ByteInfo> mem;
  /* Index into prefix pointing to the latest full memory conflict.
   * -1 if there has been no full memory conflict.
   */
  int last_full_memory_conflict;

  /* A Mutex represents a pthread_mutex_t object.
   */
  class Mutex{
  public:
    Mutex() : last_access(-1), last_lock(-1), locked(false) {}
    Mutex(int lacc) : last_access(lacc), last_lock(-1), locked(false) {}
    int last_access;
    int last_lock;
    bool locked;
  };
  /* A map containing all pthread mutex objects in the current
   * execution. The key is the position in memory of the actual
   * pthread_mutex_t object.
   */
  std::map<SymAddr,Mutex> mutexes;

  /* A CondVar represents a pthread_cond_t object. */
  class CondVar{
  public:
    CondVar() : last_signal(-1) {}
    CondVar(int init_idx) : last_signal(init_idx) {}
    /* Index in prefix of the latest call to either of
     * pthread_cond_init, pthread_cond_signal, or
     * pthread_cond_broadcast for this condition variable.
     *
     * -1 if there has been no such call.
     */
    int last_signal;
    /* For each thread which is currently waiting for this condition
     * variable, waiters contains the index into prefix of the event
     * where the thread called pthread_cond_wait and started waiting.
     */
    std::vector<int> waiters;
  };
  /* A map containing all pthread condition variable objects in the
   * current execution. The key is the position in memory of the
   * actual pthread_cond_t object.
   */
  std::map<SymAddr,CondVar> cond_vars;

  /* A Branch object is a pair of an IPid p and an alternative index
   * (see Event::alt below) i. It will be tagged on an event in the
   * execution to indicate that if instead of that event, p is allowed
   * to execute (with alternative index i), then a different trace can
   * be produced.
   */
  class Branch{
  public:
    Branch (int proc, int aux, int alt = 0, sym_ty sym = {})
      : sym(std::move(sym)), proc(proc), aux(aux), alt(alt), size(1), rowe_observed(false) {}

    Branch (const Branch &base, sym_ty sym)
      : sym(std::move(sym)), proc(base.proc), aux(base.aux),
        alt(base.alt), size(base.size), rowe_observed(false) {}

    /* Symbolic representation of the globally visible operation of this event.
     */
    sym_ty sym;
    int proc;
    int aux;
    int alt;
    int size;
    bool rowe_observed;

    bool operator<(const Branch &b) const{
      return std::tie(proc, aux, alt) < std::tie(b.proc, b.aux, b.alt);
    }
    bool operator==(const Branch &b) const{
      return proc == b.proc && aux == b.aux && alt == b.alt;
    }
  };

  struct Race {
  public:
    enum Kind : uint8_t {
      /* Any kind of event that does not block any other process */
      NONBLOCK,
      /* A nonblocking race where additionally a third event is
       * required to observe the race between the first two. */
      OBSERVED,
      /* Attempt to acquire a lock that is already locked */
      LOCK_FAIL,
      /* Race between two successful blocking lock acquisitions (with an
       * unlock event in between) */
      LOCK_SUC,
      /* A nondeterministic event that can be performed differently */
      NONDET,
      /* An event that can be blocked by other processes. Includes a set
       * "exclude" to exclude from the wakeup sequence. */
      SEQUENCE,
    };
    SymEv ev;
    Kind kind;
    int first_event;
    int second_event;
    IID<IPid> second_process;
    std::vector<unsigned> exclude; // XXX: Make me fixed_vector
    union{
      int witness_event;
      int alternative;
      int unlock_event;
    };
    static Race Nonblock(int first, int second) {
      return Race(NONBLOCK, first, second, {-1,0}, -1);
    }
    static Race Observed(int first, int second, int witness) {
      return Race(OBSERVED, first, second, {-1,0}, witness);
    }
    static Race LockFail(int first, int second, IID<IPid> process) {
      return Race(LOCK_FAIL, first, second, process, -1);
    }
    static Race LockSuc(int first, int second, int unlock) {
      return Race(LOCK_SUC, first, second, {-1,0}, unlock);
    }
    static Race Nondet(int event, int alt) {
      return Race(NONDET, event, -1, {-1,0}, alt);
    }
    static Race Sequence(int first, int second, IID<IPid> process, SymEv ev,
                         std::vector<unsigned> exclude) {
      return Race(SEQUENCE, first, second, process, std::move(ev),
                  std::move(exclude));
    }
    bool is_fail_kind() const {
      return kind == LOCK_FAIL || kind == SEQUENCE;
    }

  private:
    Race(Kind k, int f, int s, IID<IPid> p, int w) :
      kind(k), first_event(f), second_event(s), second_process(p),
      witness_event(w) {}
    Race(Kind k, int f, int s, IID<IPid> p, SymEv &&ev,
         std::vector<unsigned> &&exclude) :
      ev(std::move(ev)), kind(k), first_event(f), second_event(s),
      second_process(p), exclude(std::move(exclude)) {}
  };

  /* Locations in the trace where a process is blocked waiting for a
   * lock. All are of kind LOCK_FAIL.
   */
  std::vector<Race> lock_fail_races;

  /* All currently blocking Await-events. */
  struct BlockedAwait {
    BlockedAwait(int index, SymEv ev)
      : ev(std::move(ev)), index(index) {}
    SymEv ev;
    int index;
  };
  std::unordered_map<SymAddr, boost::container::flat_map<IPid,BlockedAwait>>
    blocked_awaits;

  /* Information about a (short) sequence of consecutive events by the
   * same thread. At most one event in the sequence may have conflicts
   * with other events, and if the sequence has a conflicting event,
   * it must be the first event in the sequence.
   */
  class Event{
  public:
    Event(const IID<IPid> &iid, sym_ty sym = {})
      : iid(iid), origin_iid(iid), md(0), clock(),
        may_conflict(false), sym(std::move(sym)),
        sleep_branch_trace_count(0) {}
    /* The identifier for the first event in this event sequence. */
    IID<IPid> iid;
    /* The IID of the program instruction which is the origin of this
     * event. For updates, this is the IID of the corresponding store
     * instruction. For other instructions origin_iid == iid.
     */
    IID<IPid> origin_iid;
    /* Metadata corresponding to the first event in this sequence. */
    const llvm::MDNode *md;
    /* The clock of the first event in this sequence. */
    VClock<IPid> clock;
    /* Indices into prefix of events that happen before this one. */
    std::vector<unsigned> happens_after;
    /* Possibly reversible races found in the current execution
     * involving this event as the main event.
     */
    std::vector<Race> races;
    /* Events that unblock the current event (and thus are not races),
     * but are not inherently needed to enable this event.
     *
     * For a lock-event, the prior unlock event does not need to be in
     * here, as it is handles specially by LockSuc races in races.
     *
     * May not contain -1
     */
    VecSet<int> happens_after_later;
    /* Is it possible for any event in this sequence to have a
     * conflict with another event?
     */
    bool may_conflict;
    /* Symbolic representation of the globally visible operation of this event.
     * Empty iff !may_conflict
     */
    sym_ty sym;
    /* The set of threads that go to sleep immediately before this
     * event sequence.
     */
    VecSet<IPid> sleep;
    /* The events that the threads in sleep will perform as their next step,
     * as determined by dry running.
     * sleep and sleep_evs are of the same size and correspond pairwise.
     */
    std::vector<sym_ty> sleep_evs;
    /* The set of sleeping threads that wake up during or after this
     * event sequence.
     */
    VecSet<IPid> wakeup;
    /* For each previous IID that has been explored at this position
     * with the exact same prefix, some number of traces (both sleep
     * set blocked and otherwise) have been
     * explored. sleep_branch_trace_count is the total number of such
     * explored traces.
     */
    uint64_t sleep_branch_trace_count;
    bool rowe_observed = false;
  };

  /* The fixed prefix of events in the current execution. This may be
   * either the complete sequence of events executed thus far in the
   * execution, or the events executed followed by the subsequent
   * events that are determined in advance to be executed.
   */
  WakeupTreeExplorationBuffer<Branch, Event> prefix;

  /* The number of threads that have been dry run since the last
   * non-dry run event was scheduled.
   */
  int dry_sleepers;

  /* The index into prefix corresponding to the last event that was
   * scheduled. Has the value -1 when no events have been scheduled.
   */
  int prefix_idx;

  /* The index of the currently expected symbolic event, as an index into
   * curev().sym. Equal to curev().sym.size() (or 0 when prefix_idx == -1) when
   * not replaying.
   */
  unsigned sym_idx;

  /* Are we currently executing an event in dry run mode? */
  bool dryrun;

  /* Are we currently replaying the events given in prefix from the
   * previous execution? Or are we executing new events by arbitrary
   * scheduling?
   */
  bool replay;

  /* The number of events that were or are going to be replayed in the
   * current computation.
   */
  int replay_point;

  /* The latest value passed to this->metadata(). */
  const llvm::MDNode *last_md;

  IPid ipid(int proc, int aux) const {
    assert(0 <= proc && proc < int(proc_to_ipid.size()));
    IPid p = proc_to_ipid[proc];
    if(0 <= aux){
      assert(aux < int(threads[p].aux_to_ipid.size()));
      p = threads[p].aux_to_ipid[aux];
    }
    return p;
  }

  Event &curev() {
    assert(0 <= prefix_idx);
    assert(prefix_idx < int(prefix.len()));
    return prefix[prefix_idx];
  }

  const Event &curev() const {
    assert(0 <= prefix_idx);
    assert(prefix_idx < int(prefix.len()));
    return prefix[prefix_idx];
  }

  const Branch &curbranch() const {
    assert(0 <= prefix_idx);
    assert(prefix_idx < int(prefix.len()));
    return prefix.branch(prefix_idx);
  }

  /* Symbolic events in Branches in the wakeup tree do not record the
   * data of memory accesses as these can change between executions.
   * branch_with_symbolic_data(i) returns a Branch of the event i, but
   * with data of memory accesses in the symbolic events.
   */
  Branch branch_with_symbolic_data(unsigned index) const {
    return Branch(prefix.branch(index), prefix[index].sym);
  }

  IID<CPid> get_iid(unsigned i) const;

  /* Perform the logic of atomic_store(), aside from recording a
   * symbolic event.
   */
  void do_atomic_store(const SymData &ml);
  /* Perform the logic of load(), aside from recording a symbolic
   * event.
   */
  void do_load(const SymAddrSize &ml);
  /* Adds the happens-before edges that result from the current event
   * reading ml. m must be mem[ml].
   * is_update indicates whether the current event is an update.
   */
  void observe_memory(SymAddr ml, ByteInfo &m,
                      VecSet<int> &seen_accesses,
                      VecSet<std::tuple<int,int,int>> &seen_pairs,
                      bool is_update);
  /* Adds the races implied by an await at position pos in prefix to
   * races. pos may be prefix.len() (corresponding to a deadlocked
   * await).
   * Returns false if an error was added */
  bool do_await(unsigned pos, const IID<IPid> &iid, const SymEv &e,
                const VClock<IPid> &above_clock, std::vector<Race> &races);

  /* Finds the index in prefix of the event of process pid that has iid-index
   * index.
   */
  std::pair<bool,unsigned> try_find_process_event(IPid pid, int index) const;
  unsigned find_process_event(IPid pid, int index) const;

  /* Pretty-prints the iid of prefix[pos]. */
  std::string iid_string(std::size_t pos) const;
  /* Pretty-prints the iid <branch.proc, branch.aux, index>. */
  std::string iid_string(const Branch &branch, int index) const;
  /* Pretty prints the wakeup tree subtree rooted at <branch,node>
   * into the buffer lines starting at line line.
   * iid_map needs to be an iid_map at <branch,node>. It is restored to
   * the value it had when calling the function before returning.
   */
  void wut_string_add_node(std::vector<std::string> &lines,
                           iid_map_t &iid_map,
                           unsigned line, Branch branch,
                           WakeupTreeRef<Branch> node) const;
#ifndef NDEBUG
  void check_symev_vclock_equiv() const;
#endif
  /* Adds a reversible co-enabled happens-before edge between the
   * current event and event.
   */
  void add_noblock_race(int event);
  /* Adds an observed race between first and second that is observed by
   * the current event.
   */
  void add_observed_race(int first, int second, int witness);
  /* Add a race between two successful mutex acquisitions (lock and the
   * current event). Unlock is the unlock event between them.
   */
  void add_lock_suc_race(int lock, int unlock);
  /* Record that the currently executing event is being blocked trying
   * to acquire a mutex, which is held by the lock event event.
   */
  void add_lock_fail_race(int event);
  /* Check if two events in the current prefix are in conflict. */
  bool do_events_conflict(int i, int j, bool assertion=false) const;
  bool do_events_conflict(const Event &fst, const Event &snd, bool assertion=false) const;
  /* Check if two symbolic events conflict. */
  bool do_events_conflict(int fst_proc, int fst_aux, const sym_ty &fst,
                          int snd_proc, int snd_aux, const sym_ty &snd, bool assertion=false) const;
  bool do_symevs_conflict(int fst_proc, int fst_aux, const SymEv &fst,
                          int snd_proc, int snd_aux, const SymEv &snd, bool assertion=false) const;
  bool is_observed_conflict(int i, int j, int k) const;
  /* Check if events fst and snd are in an observed race with thd as an
   * observer.
   */
  bool is_observed_conflict(const Event &fst, const Event &snd,
                            const Event &thd, bool rowe_obs) const;
  /* Check if two symbolic events are in an observed race with a third
   * as an observer.
   */
  bool is_observed_conflict(int fst_proc, int fst_aux, const sym_ty &fst,
                            int snd_proc, int snd_aux, const sym_ty &snd,
                            int thd_proc, int thd_aux, const sym_ty &thd, bool rowe_obs) const;
  bool is_observed_conflict(int fst_proc, int fst_aux, const SymEv &fst,
                            int snd_proc, int snd_aux, const SymEv &snd,
                            int thd_proc, int thd_aux, const SymEv &thd, bool rowe_obs) const;
  /* Reconstruct the above-vector clock of a blocked event with IID
   * iid. */
  VClock<IPid> reconstruct_blocked_clock(IID<IPid> iid) const;
  /* Reconstruct the vector clock and symbolic event of a blocked event
   * recorded in race, for example a blocked attempt at acquiring a
   * mutex.
   */
  Event reconstruct_blocked_event(const Race &race) const;
  /* Computes a mapping between proc/aux and current local clock value
   * (index) of that process after executing the prefix [0,event).
   */
  iid_map_t iid_map_at(int event) const;
  /* Plays an iid_map forward by one event. */
  void iid_map_step(iid_map_t &iid_map, const Branch &event) const;
  /* Reverses an iid_map by one event. */
  void iid_map_step_rev(iid_map_t &iid_map, const Branch &event) const;
  /* Add clocks and branches.
   *
   * All elements e in seen should either be indices into prefix, or
   * be negative. In the latter case they are ignored.
   */
  void see_events(const VecSet<int> &seen);
  /* Add clocks and branches.
   *
   * All pairs in seen should be increasing indices into prefix.
   */
  void see_event_pairs(const VecSet<std::tuple<int,int,int>> &seen);
  /* Adds a non-reversible happens-before edge between first and
   * second.
   */
  void add_happens_after(unsigned second, unsigned first);
  /* Adds a non-reversible happens-before edge between the last event
   * executed by thread (if there is such an event), and second.
   */
  void add_happens_after_thread(unsigned second, IPid thread);
  /* Computes the vector clocks of all events in a complete execution
  * sequence from happens_after and race edges.
  */
  void compute_vclocks();
  /* Keep track of whether compute_vclocks has been called yet. */
  bool has_vclocks = false;
  /* Perform planning of future executions. Requires the trace to be
   * maximal or sleepset blocked, and that the vector clocks have been
   * computed.
   */
  void do_race_detect();
  /* Records a symbolic representation of the current event.
   *
   * During replay, events are checked against the replay log. If a mismatch is
   * detected, a nondeterminism error is reported and the function returns
   * false.
   *
   * Otherwise returns true.
   */
  bool NODISCARD record_symbolic(SymEv event);
  /* When planning a reversal with a compare-exchange, the symbolic event
   * of the hoisted event must correctly indicate whether the
   * compare-exchange will succeed or fail, otherwise sleep and
   * wakeup-tree logic can break. This function updates all
   * compare-exchange operations in one event es when preceded by the
   * events prefix[0..i] ++ v
   */
  void recompute_cmpxhg_success(sym_ty &es, const std::vector<Branch> &v, int i)
    const;
  /* Recompute the observation states on the symbolic events in v. */
  void recompute_observed(std::vector<Branch> &v) const;
  void recompute_roweobs(std::vector<Branch> &v, int i) const;
  /* Check whether an await would be satisfied if played at position i
   * in the current prefix.
   */
  bool awaitcond_satisfied_before(unsigned i, const SymAddrSize &ml,
                                  const AwaitCond &cond) const;
  /* The same, but assuming that before playing the await, we play a set
   * of events given as seq (referring to events in prefix)
   */
  bool awaitcond_satisfied_by(unsigned i, const std::vector<unsigned> &seq,
                              const SymAddrSize &ml, const AwaitCond &cond) const;
  struct obs_sleep {
    struct sleeper {
      int proc;
      int aux;
      sym_ty sym;
      Option<SymAddrSize> not_if_read;
    };
    std::vector<struct sleeper> sleep;
    /* Addresses that must be read */
    std::vector<SymAddrSize> must_read;
    /* Check for pid in sleep */
    bool count(int proc, int aux) const;
  };
  /* Returns a string representation of a sleep set. */
  std::string oslp_string(const struct obs_sleep &slp) const;
  /* Traverses prefix to compute the set of threads that were sleeping
   * as the first event of prefix[i] started executing. Returns that
   * set.
   */
  struct obs_sleep obs_sleep_at(int i) const;
  /* Performs the first half of a sleep set step, adding new sleepers
   * from e.
   */
  void obs_sleep_add(struct obs_sleep &sleep, const Event &e) const;
  enum class obs_wake_res {
    CLEAR,
    CONTINUE,
    BLOCK,
  };
  /* Performs the second half of a sleep set step, removing sleepers that
   * conflict with (p, sym).
   *
   * If obs_wake_res::BLOCK is returned, then this execution has
   * blocked.
   */
  obs_wake_res obs_sleep_wake(struct obs_sleep &osleep, int proc, int aux,
                              const sym_ty &sym, bool rowe_observed = false) const;
  /* Performs the second half of a sleep set step, removing sleepers that
   * were identified as waking after event e.
   *
   * As this overload is only used on events that have already been
   * executed, it will never block, and thus has no return value.
   */
  void obs_sleep_wake(struct obs_sleep &sleep, const Event &e) const;
  void race_detect(const Race&, const struct obs_sleep&);
  void race_detect_optimal(const Race&, const struct obs_sleep&);
  /* Compute the wakeup sequence for reversing a race. */
  std::vector<Branch> wakeup_sequence(const Race&) const;
  /* Checks if a sequence of events will clear a sleep set. */
  bool sequence_clears_sleep(const std::vector<Branch> &seq,
                             const struct obs_sleep &sleep) const;
  /* Wake up all threads which are sleeping, waiting for an access
   * (type,ml). */
  void wakeup(Access::Type type, SymAddr ml);
  /* Returns true iff the thread pid has a pending store to some
   * memory location including the byte ml.
   */
  bool has_pending_store(IPid pid, SymAddr ml) const;
  /* Helper for check_for_cycles. */
  bool has_cycle(IID<IPid> *loc) const;
  /* Returns the auxiliary index of the thread or -1 if it is a real
   * thread
   */
  inline int aux_of(IPid p) const {
    bool is_aux = threads[p].cpid.is_auxiliary();
    return is_aux ? threads[p].cpid.get_aux_index() : -1;
  }
  /* Returns true when it is possible to perform a memory update from
   * the auxiliary thread pid. I.e., there should be a pending store s
   * in the buffers of the real thread corresponding to pid, the first
   * accessed byte of which is the one for which pid is
   * responsible. Furthermore, there should be no other pending stores
   * which overlap with s and which is ordered before s in the store
   * buffers.
   *
   * Pre: threads[pid].cpid.is_auxiliary()
   */
  bool is_aux_at_head(IPid pid) const;
  /* Estimate the total number of traces that have the same prefix as
   * the current one, up to the first idx events.
   */
  long double estimate_trace_count(int idx) const;
  /* Same as mark_available, but takes an IPid as thread
   * identifier.
   */
  void mark_available_ipid(IPid pid);
  /* Same as mark_unavailable, but takes an IPid as thread
   * identifier.
   */
  void mark_unavailable_ipid(IPid pid);
  /* Mutate the kind of a symbolic event, from a ROWE type of load to
   * a memory load. This is necessary in order to draw happens-before
   * edges between execution prefix and a sleep set or a wakeup
   * sequence, without keeping store buffer states.
   */
  bool mutate_sleeper(int fst_proc, int fst_aux, const sym_ty &fst,
                      int snd_proc, int snd_aux, sym_ty &snd) const;
  /* Find the latest unshielded update from each auxiliary thread of ipid
   * before before_idx that partially overlaps ml (i.e., overlaps ml with a
   * different SymAddrSize). A load of ml always happens after these updates,
   * because it was blocked until they flushed.
   */
  std::vector<int> last_unshielded_partial_flushes(IPid ipid, int before_idx,
                                                   const SymAddrSize &ml) const;
};

#endif

