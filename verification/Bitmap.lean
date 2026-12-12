import Std

structure Clause where
  pos : List String
  neg : List String

-- Pointwise evaluation: p is one document's posting-membership predicate.
def evalDNF (p : String → Bool) (q : List Clause) : Bool :=
  q.any fun c => !(c.pos.isEmpty && c.neg.isEmpty) && c.pos.all p && !(c.neg.any p)

theorem eval_sound (p : String → Bool) (q : List Clause) :
    evalDNF p q = true ↔ ∃ c ∈ q, (c.pos ≠ [] ∨ c.neg ≠ []) ∧
        (∀ t ∈ c.pos, p t = true) ∧ (∀ t ∈ c.neg, p t = false) := by
  simp [evalDNF, List.any_eq_true, List.all_eq_true, List.isEmpty_iff,
    List.any_eq_false, and_assoc]

theorem indistinguishable (p r : String → Bool) (h : ∀ t, p t = r t) (q : List Clause) :
    evalDNF p q = evalDNF r q := by rw [funext h]

def subsets : List (List String) := [[], ["alpha"], ["beta"], ["alpha", "beta"]]

def render (c : Clause) := String.intercalate " " (c.pos ++ c.neg.map ("-" ++ ·))

def main (args : List String) : IO Unit := do
  let [dir] := args | throw (IO.userError "expected scratch directory")
  let docs := subsets.map ("neutral" :: ·)
  IO.FS.writeFile (dir ++ "/docs") (String.join (docs.map fun d => String.intercalate " " d ++ "\n"))
  let clauses := subsets.flatMap fun pos => subsets.map fun neg => Clause.mk pos neg
  let sql ← IO.FS.Handle.mk (dir ++ "/cases.sql") .write
  let expected ← IO.FS.Handle.mk (dir ++ "/expected") .write
  for a in clauses do
    for b in clauses do
      let query := render a ++ " | " ++ render b
      let ids := docs.enum.filterMap fun (i, d) =>
        if evalDNF d.contains [a,b] then some (toString (i+1)) else none
      expected.putStrLn (query ++ ":" ++ String.intercalate "," ids)
      sql.putStrLn s!"SELECT '{query}:' || coalesce(string_agg(id::VARCHAR, ',' ORDER BY id), '') FROM yoneda_search('y','{query}',expand=false);"
