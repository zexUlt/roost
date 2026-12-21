#pragma once

namespace roost {

// Qt 6.12.0 only (QTBUG-151670, fixed in 6.12.1): a Text whose node has more
// than the batch threshold of children (a Markdown table) becomes a batch root
// of QSGBatchRenderer, and from its third layout on the glyph nodes it reuses
// have no matrix: the render thread crashes in Rect::map. Raising both
// thresholds keeps every node out of batch roots, at the cost of re-uploading a
// moved subtree instead of moving it by one matrix. A threshold set in the
// environment is kept. Called before the first window: the renderer reads them
// when it is made. SessionsWindow of the tests makes the same call.
void KeepTextOutOfBatchRoots();

}  // namespace roost
