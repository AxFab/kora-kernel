/*
 *      This file is part of the KoraOS project.
 *  Copyright (C) 2015  <Fabien Bavent>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Affero General Public License as
 *  published by the Free Software Foundation, either version 3 of the
 *  License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Affero General Public License for more details.
 *
 *  You should have received a copy of the GNU Affero General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   - - - - - - - - - - - - - - -
 */
#include "../cli.h"
#include <stdio.h>
#include <string.h>
#include <kora/bbtree.h>

/* Check the balanced trees: after each change, the tree must be well balanced and
 * hold exactly the expected values. */

#define TREE_MAX 512

typedef struct item {
    bool used;
    bbnode_t node;
} item_t;

static item_t items[TREE_MAX];
static bbtree_t tree;
static int tree_count;
static unsigned tree_seed;

static int tree_random(int max)
{
    tree_seed = tree_seed * 1103515245 + 12345;
    return (tree_seed >> 8) % max;
}

/* The value of each item is twice its index, so some can be looked for between */
static int tree_look(size_t value, int count)
{
    int prev = (int)(value / 2);
    int next = (int)(value + 1) / 2;
    while (prev >= 0 && (prev >= count || !items[prev].used))
        prev--;
    while (next < count && !items[next].used)
        next++;
    item_t *before = prev >= 0 ? &items[prev] : NULL;
    item_t *after = next < count ? &items[next] : NULL;
    return bbtree_search_le(&tree, value, item_t, node) == before
           && bbtree_search_ge(&tree, value, item_t, node) == after
           && bbtree_search_eq(&tree, value, item_t, node) == (before == after ? before : NULL) ? 0 : -1;
}

static int tree_change(int index, int count, bool insert)
{
    item_t *item = &items[index];
    item_t other;
    other.node.value = item->node.value = index * 2;
    int expected = item->used == insert ? -1 : 0;
    int ret = insert ? bbtree_insert(&tree, item->used ? &other.node : &item->node) : bbtree_remove(&tree, index * 2);
    if (ret != expected)
        return cli_error("Wrong result to %s the value %d", insert ? "insert" : "remove", index * 2);
    if (ret == 0) {
        item->used = insert;
        tree_count += insert ? 1 : -1;
    }
    if (tree.count_ != tree_count || bbtree_check(tree.root_) != tree_count)
        return cli_error("Broken tree when we %s the value %d", insert ? "insert" : "remove", index * 2);
    if (tree_look(tree_random(count * 2 + 2), count) != 0)
        return cli_error("Wrong search on the tree");
    return 0;
}

static void tree_reset()
{
    memset(items, 0, sizeof(items));
    bbtree_init(&tree);
    tree_count = 0;
}

/* BBTREE rounds: each round uses a tree of another size */
int do_bbtree(void *ctx, size_t *params)
{
    int rounds = (int)params[0];
    tree_seed = 0x1234567;
    // Small trees: remove each of the values, for several orders of insertion
    for (int count = 1; count <= 40; ++count) {
        for (int i = 0; i < count; ++i) {
            for (int order = 0; order < 3; ++order) {
                tree_reset();
                for (int j = 0; j < count; ++j) {
                    int k = order == 0 ? j : order == 1 ? count - 1 - j : (j * 41) % count;
                    if (tree_change(k, count, true) != 0)
                        return -1;
                }
                if (tree_change(i, count, false) != 0)
                    return -1;
            }
        }
    }

    // Larger ones: mix both, then remove everything
    for (int i = 0; i < rounds; ++i) {
        int count = 2 + tree_random(TREE_MAX - 2);
        tree_reset();
        for (int j = 0; j < count * 4; ++j) {
            if (tree_change(tree_random(count), count, tree_random(3) != 0) != 0)
                return -1;
        }
        for (int j = 0; j < count; ++j) {
            int k = i % 2 ? j : count - 1 - j;
            if (items[k].used && tree_change(k, count, false) != 0)
                return -1;
        }
        if (tree.count_ != 0 || bbtree_first(&tree, item_t, node) != NULL)
            return cli_error("The tree isn't empty");
    }
    return 0;
}
