# Preserve DFS order for candidate patches because it selects the border
# reference color. Once the component is too large to qualify, queue each
# remaining pixel just once (0 unseen, 2 queued, 1 visited).
jxrc_jxl_source(enc_patch_dictionary
    "queue.clear();" "decltype(queue)().swap(queue);"
    "if (visited_row[cur.second * visited_stride + cur.first]) continue;"
    "if (visited_row[cur.second * visited_stride + cur.first] == 1) continue;"
    "stack.push_back(next);" [=[auto& visit = visited_row[next.second * visited_stride + next.first];
              if (visit == 0) {
                if (max_x - min_x >= kMaxPatchSize ||
                    max_y - min_y >= kMaxPatchSize) {
                  visit = 2;
                }
                stack.push_back(next);
              }]=])
