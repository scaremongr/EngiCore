using System;
using System.Collections.Generic;

namespace AiDwgCore.Spatial
{
    public sealed class RTreeEntry<T>
    {
        public Box2D Bounds;
        public T Value;

        public RTreeEntry(Box2D bounds, T value)
        {
            Bounds = bounds;
            Value = value;
        }
    }

    /// <summary>
    /// Fast 2D R-tree supporting incremental inserts, STR-style bulk loading,
    /// bounding-box queries, radius queries, and k-nearest neighbor searches.
    /// </summary>
    public sealed class RTree2D<T>
    {
        private const int MaxEntries = 12;

        private sealed class Node
        {
            public Box2D Bounds = Box2D.Empty;
            public bool IsLeaf = true;
            public List<Node> Children;
            public List<RTreeEntry<T>> Items;

            public void RecalculateBounds()
            {
                Bounds = Box2D.Empty;
                if (IsLeaf)
                {
                    if (Items == null) return;
                    for (int i = 0; i < Items.Count; i++)
                        Bounds.Include(Items[i].Bounds);
                }
                else
                {
                    if (Children == null) return;
                    for (int i = 0; i < Children.Count; i++)
                        Bounds.Include(Children[i].Bounds);
                }
            }
        }

        private Node _root = new Node { IsLeaf = true, Items = new List<RTreeEntry<T>>() };
        public int Count { get; private set; }
        public Box2D TotalBounds => _root.Bounds;

        public void Clear()
        {
            _root = new Node { IsLeaf = true, Items = new List<RTreeEntry<T>>() };
            Count = 0;
        }

        public void Insert(Box2D bounds, T value)
        {
            if (!bounds.IsValid) return;
            var entry = new RTreeEntry<T>(bounds, value);
            Count++;

            var split = InsertRecursive(_root, entry);
            if (split != null)
            {
                var newRoot = new Node
                {
                    IsLeaf = false,
                    Children = new List<Node>(2) { _root, split }
                };
                newRoot.RecalculateBounds();
                _root = newRoot;
            }
        }

        public void BulkLoad(IList<RTreeEntry<T>> entries)
        {
            Clear();
            if (entries == null || entries.Count == 0) return;

            var valid = new List<RTreeEntry<T>>(entries.Count);
            for (int i = 0; i < entries.Count; i++)
            {
                if (entries[i] != null && entries[i].Bounds.IsValid)
                    valid.Add(entries[i]);
            }
            Count = valid.Count;
            if (valid.Count == 0) return;

            var level = BuildStrLeafLevelList(valid);
            while (level.Count > 1)
                level = BuildStrParentLevelList(level);
            _root = level[0];
        }

        // Helper field replacement: unify BulkLoad into _root directly
        private List<Node> BuildStrLeafLevelList(List<RTreeEntry<T>> items)
        {
            items.Sort((a, b) => a.Bounds.Center.X.CompareTo(b.Bounds.Center.X));
            int leafCount = (int)Math.Ceiling((double)items.Count / MaxEntries);
            int sliceCount = Math.Max(1, (int)Math.Ceiling(Math.Sqrt(leafCount)));
            int sliceSize = (int)Math.Ceiling((double)items.Count / sliceCount);

            var nodes = new List<Node>(leafCount);
            for (int s = 0; s < items.Count; s += sliceSize)
            {
                int len = Math.Min(sliceSize, items.Count - s);
                items.Sort(s, len, Comparer<RTreeEntry<T>>.Create((a, b) => a.Bounds.Center.Y.CompareTo(b.Bounds.Center.Y)));
                for (int i = s; i < s + len; i += MaxEntries)
                {
                    int nLen = Math.Min(MaxEntries, (s + len) - i);
                    var leaf = new Node
                    {
                        IsLeaf = true,
                        Items = new List<RTreeEntry<T>>(nLen)
                    };
                    for (int k = 0; k < nLen; k++)
                        leaf.Items.Add(items[i + k]);
                    leaf.RecalculateBounds();
                    nodes.Add(leaf);
                }
            }
            return nodes;
        }

        private List<Node> BuildStrParentLevelList(List<Node> children)
        {
            children.Sort((a, b) => a.Bounds.Center.X.CompareTo(b.Bounds.Center.X));
            int parentCount = (int)Math.Ceiling((double)children.Count / MaxEntries);
            int sliceCount = Math.Max(1, (int)Math.Ceiling(Math.Sqrt(parentCount)));
            int sliceSize = (int)Math.Ceiling((double)children.Count / sliceCount);

            var parents = new List<Node>(parentCount);
            for (int s = 0; s < children.Count; s += sliceSize)
            {
                int len = Math.Min(sliceSize, children.Count - s);
                children.Sort(s, len, Comparer<Node>.Create((a, b) => a.Bounds.Center.Y.CompareTo(b.Bounds.Center.Y)));
                for (int i = s; i < s + len; i += MaxEntries)
                {
                    int nLen = Math.Min(MaxEntries, (s + len) - i);
                    var p = new Node
                    {
                        IsLeaf = false,
                        Children = new List<Node>(nLen)
                    };
                    for (int k = 0; k < nLen; k++)
                        p.Children.Add(children[i + k]);
                    p.RecalculateBounds();
                    parents.Add(p);
                }
            }
            return parents;
        }

        public static RTree2D<T> BuildFrom(IList<RTreeEntry<T>> entries)
        {
            var tree = new RTree2D<T>();
            tree.BulkLoad(entries);
            return tree;
        }

        private Node InsertRecursive(Node node, RTreeEntry<T> entry)
        {
            node.Bounds.Include(entry.Bounds);
            if (node.IsLeaf)
            {
                node.Items.Add(entry);
                if (node.Items.Count > MaxEntries)
                    return SplitLeaf(node);
                return null;
            }

            Node bestChild = node.Children[0];
            double bestEnlargement = double.PositiveInfinity;
            double bestArea = double.PositiveInfinity;

            for (int i = 0; i < node.Children.Count; i++)
            {
                var c = node.Children[i];
                double area = c.Bounds.Area;
                double unionArea = Box2D.Union(c.Bounds, entry.Bounds).Area;
                double enlargement = unionArea - area;
                if (enlargement < bestEnlargement || (Math.Abs(enlargement - bestEnlargement) < 1e-9 && area < bestArea))
                {
                    bestEnlargement = enlargement;
                    bestArea = area;
                    bestChild = c;
                }
            }

            var splitChild = InsertRecursive(bestChild, entry);
            if (splitChild != null)
            {
                node.Children.Add(splitChild);
                if (node.Children.Count > MaxEntries)
                    return SplitInternal(node);
            }
            return null;
        }

        private static Node SplitLeaf(Node node)
        {
            var all = node.Items;
            var total = node.Bounds;
            if (total.Width >= total.Height)
                all.Sort((a, b) => a.Bounds.Center.X.CompareTo(b.Bounds.Center.X));
            else
                all.Sort((a, b) => a.Bounds.Center.Y.CompareTo(b.Bounds.Center.Y));

            int mid = all.Count / 2;
            var sibling = new Node
            {
                IsLeaf = true,
                Items = all.GetRange(mid, all.Count - mid)
            };
            all.RemoveRange(mid, all.Count - mid);
            node.RecalculateBounds();
            sibling.RecalculateBounds();
            return sibling;
        }

        private static Node SplitInternal(Node node)
        {
            var all = node.Children;
            var total = node.Bounds;
            if (total.Width >= total.Height)
                all.Sort((a, b) => a.Bounds.Center.X.CompareTo(b.Bounds.Center.X));
            else
                all.Sort((a, b) => a.Bounds.Center.Y.CompareTo(b.Bounds.Center.Y));

            int mid = all.Count / 2;
            var sibling = new Node
            {
                IsLeaf = false,
                Children = all.GetRange(mid, all.Count - mid)
            };
            all.RemoveRange(mid, all.Count - mid);
            node.RecalculateBounds();
            sibling.RecalculateBounds();
            return sibling;
        }

        public List<RTreeEntry<T>> Query(Box2D searchBox, double eps = 0.0)
        {
            var results = new List<RTreeEntry<T>>();
            if (!searchBox.IsValid || Count == 0) return results;
            QueryRecursive(_root, searchBox, eps, results);
            return results;
        }

        private static void QueryRecursive(Node node, Box2D searchBox, double eps, List<RTreeEntry<T>> results)
        {
            if (node == null || !node.Bounds.Intersects(searchBox, eps))
                return;

            if (node.IsLeaf)
            {
                for (int i = 0; i < node.Items.Count; i++)
                {
                    if (node.Items[i].Bounds.Intersects(searchBox, eps))
                        results.Add(node.Items[i]);
                }
            }
            else
            {
                for (int i = 0; i < node.Children.Count; i++)
                    QueryRecursive(node.Children[i], searchBox, eps, results);
            }
        }

        public List<RTreeEntry<T>> QueryRadius(double cx, double cy, double radius)
        {
            var box = new Box2D(cx - radius, cy - radius, cx + radius, cy + radius);
            var candidates = Query(box);
            double r2 = radius * radius;
            var res = new List<RTreeEntry<T>>(candidates.Count);
            for (int i = 0; i < candidates.Count; i++)
            {
                if (candidates[i].Bounds.DistanceSquaredTo(cx, cy) <= r2)
                    res.Add(candidates[i]);
            }
            return res;
        }

        // Lower bounds only. The caller can stop once the next box is farther than
        // its last accepted curve, even when an attribute filter rejects many hits.
        internal IEnumerable<RTreeEntry<T>> InDistanceOrder(double x, double y)
        {
            if (!_root.Bounds.IsValid) yield break;
            var queue = new SortedSet<(double d2, int order, Node node, RTreeEntry<T> entry)>(
                Comparer<(double d2, int order, Node node, RTreeEntry<T> entry)>.Create((a, b) =>
                {
                    int cmp = a.d2.CompareTo(b.d2);
                    return cmp != 0 ? cmp : a.order.CompareTo(b.order);
                }));
            int order = 0;
            queue.Add((0, order++, _root, null));
            while (queue.Count != 0)
            {
                var next = queue.Min;
                queue.Remove(next);
                if (next.entry != null)
                    yield return next.entry;
                else if (next.node.IsLeaf)
                    foreach (var item in next.node.Items)
                        queue.Add((item.Bounds.DistanceSquaredTo(x, y), order++, null, item));
                else
                    foreach (var child in next.node.Children)
                        queue.Add((child.Bounds.DistanceSquaredTo(x, y), order++, child, null));
            }
        }

        public List<RTreeEntry<T>> Nearest(double x, double y, int maxCount = 10, double maxDist = double.PositiveInfinity)
        {
            var all = new List<(double dist2, RTreeEntry<T> item)>();
            double maxD2 = double.IsInfinity(maxDist) ? double.PositiveInfinity : maxDist * maxDist;
            CollectWithinDistance(_root, x, y, maxD2, all);
            all.Sort((a, b) => a.dist2.CompareTo(b.dist2));
            int take = Math.Min(maxCount, all.Count);
            var outList = new List<RTreeEntry<T>>(take);
            for (int i = 0; i < take; i++)
                outList.Add(all[i].item);
            return outList;
        }

        private static void CollectWithinDistance(
            Node node, double x, double y, double maxD2,
            List<(double dist2, RTreeEntry<T> item)> acc)
        {
            if (node == null || !node.Bounds.IsValid) return;
            if (node.Bounds.DistanceSquaredTo(x, y) > maxD2) return;

            if (node.IsLeaf)
            {
                for (int i = 0; i < node.Items.Count; i++)
                {
                    double d2 = node.Items[i].Bounds.DistanceSquaredTo(x, y);
                    if (d2 <= maxD2)
                        acc.Add((d2, node.Items[i]));
                }
            }
            else
            {
                for (int i = 0; i < node.Children.Count; i++)
                    CollectWithinDistance(node.Children[i], x, y, maxD2, acc);
            }
        }
    }
}
