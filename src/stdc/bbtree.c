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
#include <kora/bbtree.h>
#include <assert.h>
#include <kernel/mods.h>

/*
  This is an AA-tree: a red-black tree where only the right child might be on the
  same level as its parent.

  The stack of the kernel is small, so nothing is recursive here. We go down the
  tree with a loop, then go back to the root with the link to the parent.

  The end of a branch is always the same node, shared by all the trees: it's never
  written, as each tree has its own lock.
 */
static const bbnode_t _NIL = {
    (bbnode_t *)&_NIL, (bbnode_t *)&_NIL, (bbnode_t *)&_NIL, 0, 0
};

#define __NIL ((bbnode_t *)&_NIL)

void bbtree_init(bbtree_t *tree)
{
    tree->root_ = __NIL;
    tree->count_ = 0;
}

static void bbtree_set_left(bbnode_t *node, bbnode_t *child)
{
    node->left_ = child;
    if (child != __NIL)
        child->parent_ = node;
}

static void bbtree_set_right(bbnode_t *node, bbnode_t *child)
{
    node->right_ = child;
    if (child != __NIL)
        child->parent_ = node;
}

/* Put a node, or nothing, at the place of a child of `parent` */
static void bbtree_replace(bbtree_t *tree, bbnode_t *parent, bbnode_t *old, bbnode_t *node)
{
    if (parent == __NIL) {
        tree->root_ = node;
        if (node != __NIL)
            node->parent_ = __NIL;
    } else if (parent->left_ == old)
        bbtree_set_left(parent, node);
    else
        bbtree_set_right(parent, node);
}

/* Swap the pointers of horizontal left links. The caller links the result.
*         |             |
*    L <- T             L -> T
*   / \    \     =>    /    / \
*  A   B    R         A    B   R
*/
static bbnode_t *bbtree_skew(bbnode_t *node)
{
    if (node == __NIL || node->left_->level_ != node->level_)
        return node;

    bbnode_t *temp = node->left_;
    bbtree_set_left(node, temp->right_);
    bbtree_set_right(temp, node);
    return temp;
}

/* If we have two horizontal right links.
* Take the middle node, elevate it, and return it. The caller links the result.
*    |                      |
*    T -> R -> X            R
*   /    /         =>      / \
*  A    B                 T   X
*                        / \
*                       A   B
*/
static bbnode_t *bbtree_split(bbnode_t *node)
{
    if (node == __NIL || node->right_->right_->level_ != node->level_)
        return node;

    bbnode_t *temp = node->right_;
    bbtree_set_right(node, temp->left_);
    bbtree_set_left(temp, node);
    temp->level_++;
    return temp;
}

/* After a removal, one of the children might be two levels below */
static bbnode_t *bbtree_rebalance(bbnode_t *node)
{
    if (node->left_->level_ >= node->level_ - 1 && node->right_->level_ >= node->level_ - 1)
        return node;

    node->level_--;
    if (node->right_->level_ > node->level_)
        node->right_->level_ = node->level_;
    node = bbtree_skew(node);
    bbtree_set_right(node, bbtree_skew(node->right_));
    if (node->right_ != __NIL)
        bbtree_set_right(node->right_, bbtree_skew(node->right_->right_));
    node = bbtree_split(node);
    bbtree_set_right(node, bbtree_split(node->right_));
    return node;
}

int bbtree_insert(bbtree_t *tree, bbnode_t *node)
{
    // Look for the place of a new leaf
    bbnode_t *parent = __NIL;
    bbnode_t *next = tree->root_;
    while (next != __NIL) {
        if (node->value == next->value)
            return -1;
        parent = next;
        next = node->value < next->value ? next->left_ : next->right_;
    }

    node->level_ = 1;
    node->left_ = __NIL;
    node->right_ = __NIL;
    node->parent_ = parent;
    if (parent == __NIL)
        tree->root_ = node;
    else if (node->value < parent->value)
        parent->left_ = node;
    else
        parent->right_ = node;
    tree->count_++;

    // Go back to the root, and rebalance
    while (parent != __NIL) {
        bbnode_t *old = parent;
        parent = old->parent_;
        bbtree_replace(tree, parent, old, bbtree_split(bbtree_skew(old)));
    }
    return 0;
}

int bbtree_remove(bbtree_t *tree, size_t value)
{
    bbnode_t *node = tree->root_;
    while (node != __NIL && node->value != value)
        node = value < node->value ? node->left_ : node->right_;
    if (node == __NIL)
        return -1;

    // Only a node of the last level can be removed. The next value is always
    // there, so this one is moved to the place of the node.
    bbnode_t *last = node;
    if (node->right_ != __NIL)
        last = bbtree_left_(node->right_);
    assert(last->left_ == __NIL && last->level_ == 1);
    bbnode_t *parent = last->parent_;
    bbtree_replace(tree, parent, last, last->right_);
    if (last != node) {
        if (parent == node)
            parent = last;
        last->level_ = node->level_;
        bbtree_set_left(last, node->left_);
        bbtree_set_right(last, node->right_);
        bbtree_replace(tree, node->parent_, node, last);
        last->parent_ = node->parent_;
    }
    tree->count_--;

    // Go back to the root, and rebalance
    while (parent != __NIL) {
        bbnode_t *old = parent;
        parent = old->parent_;
        bbtree_replace(tree, parent, old, bbtree_rebalance(old));
    }
    return 0;
}

/* Find the node on extreme left side  */
bbnode_t *bbtree_left_(bbnode_t *node)
{
    if (node == __NIL)
        return NULL;

    while (node->left_ != __NIL)
        node = node->left_;

    return node;
}

/* Find the node on extreme right side  */
bbnode_t *bbtree_right_(bbnode_t *node)
{
    if (node == __NIL)
        return NULL;

    while (node->right_ != __NIL)
        node = node->right_;

    return node;
}

bbnode_t *bbtree_next_(bbnode_t *root)
{
    if (root->right_ != __NIL)
        return bbtree_left_(root->right_);

    for (; root->parent_ != __NIL; root = root->parent_) {
        if (root->parent_->right_ != root)
            return root->parent_;
    }

    return NULL;
}

bbnode_t *bbtree_previous_(bbnode_t *root)
{
    if (root->left_ != __NIL)
        return bbtree_right_(root->left_);

    for (; root->parent_ != __NIL; root = root->parent_) {
        if (root->parent_->left_ != root)
            return root->parent_;
    }

    return NULL;
}

/* Look for a value. If there is none, take the previous one (accept < 0), the next
 * one (accept > 0), or nothing. */
bbnode_t *bbtree_search_(bbnode_t *node, size_t value, int accept)
{
    bbnode_t *best = NULL;
    while (node != __NIL) {
        if (node->value == value)
            return node;

        if (node->value > value) {
            if (accept > 0)
                best = node;
            node = node->left_;
        } else {
            if (accept < 0)
                best = node;
            node = node->right_;
        }
    }
    return best;
}

/* Check the links, the order and the levels of a complete tree, from its root.
 * Returns the number of nodes or -1. */
int bbtree_check(bbnode_t *root)
{
    int count = 0;
    bbnode_t *last = NULL;
    if (root == __NIL)
        return 0;
    if (root->parent_ != __NIL)
        return -1;
    for (bbnode_t *node = bbtree_left_(root); node != NULL; node = bbtree_next_(node)) {
        bbnode_t *left = node->left_;
        bbnode_t *right = node->right_;
        if ((left != __NIL && left->parent_ != node) || (right != __NIL && right->parent_ != node))
            return -1; // Bad link with a child
        if (last != NULL && last->value >= node->value)
            return -1; // Wrong order
        if (left->level_ != node->level_ - 1)
            return -1; // Only the right link can be horizontal
        if (right->level_ != node->level_ && right->level_ != node->level_ - 1)
            return -1; // Wrong level
        if (right->right_->level_ >= node->level_)
            return -1; // Two horizontal links
        last = node;
        count++;
    }
    return count;
}

EXPORT_SYMBOL(bbtree_init, 0);
EXPORT_SYMBOL(bbtree_insert, 0);
EXPORT_SYMBOL(bbtree_remove, 0);
EXPORT_SYMBOL(bbtree_left_, 0);
EXPORT_SYMBOL(bbtree_right_, 0);
EXPORT_SYMBOL(bbtree_next_, 0);
EXPORT_SYMBOL(bbtree_previous_, 0);
EXPORT_SYMBOL(bbtree_search_, 0);
