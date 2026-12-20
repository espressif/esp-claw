-- Per-query catalog window: pages stay keyed; UI binds a contiguous item list for the current query.
local Window = {}
Window.__index = Window

local function key_of(kind, id)
    return kind .. ":" .. id
end

function Window.new(kind)
    return setmetatable({
        kind = kind,
        pages_loaded = 1,
        page_data = {}, -- [page] = { items = {...}, has_more = bool }
        items = {},
        has_more = false,
        load_job = nil,
        more_job = nil,
        error = nil,
        revision = 0,
    }, Window)
end

function Window:reset_pages()
    self.pages_loaded, self.page_data, self.items, self.has_more = 1, {}, {}, false
    self.load_job, self.more_job, self.error = nil, nil, nil
    self.revision = self.revision + 1
end

-- Rebuild the flat item list from cached pages; annotate with receipts and fill by_key.
function Window:rebuild(strip_nulls, pkg_catalog, query_for_page, receipts, by_key)
    local items, has_more, pages = {}, false, 0
    for page_number = 1, self.pages_loaded do
        local page = strip_nulls(pkg_catalog(query_for_page(page_number)))
        if not page then break end
        local annotated = {}
        for _, item in ipairs(page.items or {}) do
            local key = key_of(self.kind, item.id)
            local receipt = receipts[key]
            item.kind, item.key, item.name = self.kind, key, item.name or item.id
            item.latest_version, item.version = item.version, receipt and receipt.version
            annotated[#annotated + 1] = item
            items[#items + 1] = item
            by_key[key] = item
        end
        self.page_data[page_number] = { items = annotated, has_more = page.has_more }
        has_more, pages = page.has_more, page_number
    end
    self.items, self.has_more, self.pages_loaded = items, has_more, math.max(1, pages)
    self.revision = self.revision + 1
end

function Window:mark_page_loaded(page)
    self.pages_loaded = math.max(self.pages_loaded, page)
end

return Window
