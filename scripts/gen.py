#!/usr/bin/env python3

import random
import argparse
import sys

from datetime import datetime

def generate_testcase(n, num_txns, max_ops_per_txn=32, read_prob=0.6, seed=None):
    """
    Generate a test case string:
      - n (clients)
      - "0-(n-1) o"
      - num_txns transactions (serialized). Each:
          {client} S {txn_id}
          zero or more ops: "{client} R {addr}" or "{client} W {addr} {newval}"
          {client} C {txn_id}
      - "0-(n-1) x"
    """
    assert n >= 1, "n must be >= 1"
    assert num_txns >= 1, "num_txn must be >= 1"
    assert max_ops_per_txn >= 1, "max_ops_per_txn must be >= 1"
    if seed is not None:
        random.seed(seed)
    else:
        random.seed(datetime.now().timestamp())
    
    out_lines = []
    out_lines.append(str(n))
    out_lines.append(f"0-{n-1} o")
    
    for txn_id in range(1, num_txns + 1):
        client = random.randrange(n)  # choose client for this transaction
        out_lines.append(f"{client} S {txn_id}")
        
        ops = random.randint(1, max_ops_per_txn)
        for _ in range(ops):
            addr = random.randint(0, 255)
            if random.random() < read_prob:
                out_lines.append(f"{client} R {addr}")
            else:
                val = random.randint(0, 2**32 - 1)  # unsigned 32-bit integer
                out_lines.append(f"{client} W {addr} {val}")
        
        out_lines.append(f"{client} C {txn_id}")
    
    out_lines.append(f"0-{n-1} x")
    return "\n".join(out_lines)

if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="Generate serialized transaction test cases."
    )

    parser.add_argument("clients", type=int, help="Number of clients (n)")
    parser.add_argument("max_txns", type=int, help="Maximum number of transactions")
    parser.add_argument("max_ops", type=int, help="Maximum operations per transaction")

    # If no args provided, print help and exit
    if len(sys.argv) == 1:
        parser.print_help(sys.stderr)
        sys.exit(1)

    args = parser.parse_args()

    if args.clients < 1:
        print("Number of clients must be >= 1", file=sys.stderr)
        sys.exit(1)

    if args.max_txns < 1:
        print("max_txns must be >= 1", file=sys.stderr)
        sys.exit(1)

    if args.max_ops < 1:
        print("max_ops must be >= 1", file=sys.stderr)
        sys.exit(1)

    if args.max_ops > 32:
        print("max_ops must be <= 32", file=sys.stderr)
        sys.exit(1)

    output = generate_testcase(args.clients, args.max_txns, args.max_ops)
    print(output) 

