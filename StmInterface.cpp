#include "StmInterface.hpp"

#include <iostream>
#include <thread>
#include <unordered_map>
#include <map>
#include <set>
#include <memory>
#include <vector>
#include <atomic>
#include <mutex>
#include <shared_mutex>

using u32 = uint32_t;

struct CellSnapshot {
	u32 value;
	u32 version;
};

struct Transaction 
{
    u32 id;
    intmax_t timestamp;
    u32 retry_count;

    std::vector<StmCommand> commands;               // commands issued by client (for replaying)
    std::vector<StmCommand> results;                // results of executing each command
    std::map<u32, u32> readSet;                     // reads from global memory, maps addr to readVersion
    std::map<u32, CellSnapshot> writeSet;           // writes to global memory
	std::set<u32> relevantAddresses;                // ordered set of addresses read/write from

    static const u32 STARVATION_THRESHOLD = 10;
    static const u32 MAX_DELAY = 1000;
    static const u32 BASE_DELAY = 10;

    Transaction(u32 id, intmax_t ts): id(id), timestamp(ts), retry_count(0) {
        commands = {};
        results = {};
        readSet = {};
        writeSet = {};
		relevantAddresses = {};
    }
};

struct VersionedCell {
    std::atomic<u32> value{0};
    std::atomic<u32> version{0};

    VersionedCell() = default;

    VersionedCell(u32 val, u32 ver) {
        value.store(val, std::memory_order_relaxed);
        version.store(ver, std::memory_order_relaxed);
    }
};

std::atomic<intmax_t> gClock {0};
VersionedCell gMem[MEMORY_CAPACITY];
std::shared_mutex mutexes[MEMORY_CAPACITY]; // shared mutex per memory address
std::shared_mutex gCommitMutex; // global commit mutex to guarantee fairness

// Retry logic
void replay_transaction(Transaction& tx, std::unordered_map<u32, CellSnapshot> &memSnapshot) 
{
    tx.readSet.clear();
    tx.writeSet.clear();
    tx.results.clear();

    for (const StmCommand& cmd : tx.commands) 
    {
        if (cmd.type == StmCommandType::WRITE) 
        {
			// fetch version in the mem snapshot before this txn started
			u32 initVersion = memSnapshot[cmd.address].version;
			u32 nextVersion = initVersion + 1;
            tx.writeSet[cmd.address] = {cmd.value, nextVersion};
            tx.results.push_back(cmd);
            continue;
        }

        if (cmd.type == StmCommandType::READ) 
        {
            u32 addr = cmd.address;
            // if we already have a buffered write to this addr, return that
            if (tx.writeSet.count(addr))
            {
                tx.results.emplace_back(tx.id, addr, tx.writeSet[addr].value, StmCommandType::READ);
                continue;
            }

            // otherwise do a consistent read from global mem snapshot
            CellSnapshot &cell = memSnapshot[addr];
			tx.readSet[addr] = cell.version; 
			u32 value = cell.value;
			tx.results.emplace_back(tx.id, addr, value, StmCommandType::READ);
        }
    }
}

// Force all other threads to yield and let this tx commit first
void replay_and_commit(Transaction& tx) 
{
    tx.timestamp = gClock.fetch_add(1, std::memory_order_acq_rel) + 1;
    intmax_t newVersion = tx.timestamp + 1;

    for (const StmCommand& cmd : tx.commands) 
    {
        if (cmd.type == StmCommandType::WRITE) 
        {
            gMem[cmd.address].value.store(cmd.value, std::memory_order_release); 
            gMem[cmd.address].version.store(newVersion, std::memory_order_release); 
            tx.results.push_back(cmd);
            continue;
        }
        if (cmd.type == StmCommandType::READ) 
        {
		    u32 val = gMem[cmd.address].value.load(std::memory_order_acquire);
            tx.results.emplace_back(tx.id, cmd.address, val, StmCommandType::READ); 
            continue;
        }
    }
    Output::CommitTransaction(
        tx.id, 
        tx.results,
        tx.timestamp
    );
    return;
}

void StmInterface::Accept(ClientConnection connection)
{
	auto connectionThread = std::thread(&StmInterface::ConnectionThread, this, std::move(connection));
	connectionThread.detach();
}

void StmInterface::ConnectionThread(ClientConnection connection)
{
    std::unique_ptr<Transaction> tx; // The active transaction

	while(true)
	{
		StmCommand input {};
		switch(connection.ReadInput(input))
		{
			case ReadResult::ERROR: SyncCerr {} << "Error reading input" << std::endl;
			case ReadResult::END_OF_FILE: return;
			case ReadResult::SUCCESS: break;
		}

		// Functions for printing output actions in the prescribed format are
		// provided in the Output class:
		switch(input.type)
		{
			case StmCommandType::START: 
			{
			    // Create new instance of Transaction object and manage it using unique_ptr
			    auto startTime = gClock.load(std::memory_order_acquire);
			    tx = std::make_unique<Transaction>(input.transactionId, startTime);
			    break;
			}
			case StmCommandType::COMMIT: 
			{
			    while (true) 
			    {
			        // Fairness hammer, force all other threads to allow current thread to proceed
			        if (tx->retry_count > Transaction::STARVATION_THRESHOLD)
			        {
			            // Acquire X-lock on global commit mutex
			            std::unique_lock<std::shared_mutex> xLock(gCommitMutex);
			            replay_and_commit(*tx);
			            break;
			        }

			        // apply exponential backoff based on number of retries
			        // to avoid contention on locks and wasted attempts
			        u32 exp_delay = std::min(
			            Transaction::MAX_DELAY, 
			            Transaction::BASE_DELAY * (1 << (tx->retry_count))
			        );
			        std::this_thread::sleep_for(std::chrono::microseconds(exp_delay));

			        // acquire S-lock on global commit mutex
			        std::shared_lock<std::shared_mutex> sLock(gCommitMutex); 

					// we need to get a snapshot copy of all addresses where this transaction
					// does reads and/or writes
					std::unordered_map<u32, CellSnapshot> memSnapshot = {};
					
					{ // acquire lock on relevant addresses, ensuring state is consistent
						std::vector<std::shared_lock<std::shared_mutex>> locks;

						// acquire shared mutex for each memory addr in ascending order
						for (u32 addr : tx->relevantAddresses) 
						{
						    locks.emplace_back(mutexes[addr]);
						}

						for (u32 address : tx->relevantAddresses)
						{
							CellSnapshot cellCopy{
								gMem[address].value.load(std::memory_order_acquire),
  								gMem[address].version.load(std::memory_order_acquire)
							}; 
							memSnapshot[address] = cellCopy;
						}
					} // release shared mutexes
                    
                    replay_transaction(*tx, memSnapshot); // replay_transaction doesn't touch global mem at all

                    {
                        std::vector<std::shared_lock<std::shared_mutex>> readLocks;
                        std::vector<std::unique_lock<std::shared_mutex>> writeLocks;

                        for (u32 addr : tx->relevantAddresses) 
                        {
                            if (tx->writeSet.count(addr)) 
                            {
                                // acquire exlusive mutexes
                                writeLocks.emplace_back(mutexes[addr]);
                            }
                            else 
                            {
                                // acquire shared mutexes
                                readLocks.emplace_back(mutexes[addr]);
                            }
                        }

                        // Now all read/write addr are locked so we can safely read from global memory

                        bool valid = true;
                        for (auto& [addr, updatedCell] : tx->writeSet) 
                        {
							u32 currentVer = gMem[addr].version.load(std::memory_order_acquire);
							if (currentVer != updatedCell.version - 1)
							{
								// another txn wrote, so we should restart
								valid = false;
								break;
							}
                        }

                        for (auto& [addr, readVersion] : tx->readSet)
                        {
                            u32 currentVersion = gMem[addr].version.load(std::memory_order_acquire);
                            if (currentVersion != readVersion) {
                                valid = false;
                                break;
                            }
                        }

                        if (!valid) {
                            tx->retry_count++;
                            continue; // retry
                        }

                        // increment timestamp on successful commit
                        tx->timestamp = gClock.fetch_add(1, std::memory_order_acq_rel) + 1;

                        // Commit the writes
                        for (auto& [addr, updatedCell] : tx->writeSet) 
                        {
							u32 val = updatedCell.value;
							u32 newVersion = updatedCell.version;
                            gMem[addr].value.store(val, std::memory_order_release);
                            gMem[addr].version.store(newVersion, std::memory_order_release);
                        }

                        Output::CommitTransaction(
                            tx->id, 
                            tx->results,
                            tx->timestamp
                        );
                        break;
                    }
                } // Retry end

                break; // case StmCommandType::COMMIT
			}
			case StmCommandType::READ: 
			case StmCommandType::WRITE: 
			{
			    tx->commands.push_back(input);
				u32 addr = input.address;
				tx->relevantAddresses.insert(addr);
			    break;	
			}
			default: 
			{
				SyncCerr {}
				    << "Got command: " << static_cast<char>(input.type) << " " << input.transactionId
					<< ", Address: " << input.address
					<< ", value: " << input.value << std::endl;

				// Remember to take timestamp at the appropriate time, or compute
				// an appropriate timestamp!
				auto outputTime = GetCurrentTimestamp();

				// Check the parameter names in `IO.hpp`.
				Output::CommitTransaction(input.transactionId, {input}, outputTime);
				break;
			}
		}
	}
}
