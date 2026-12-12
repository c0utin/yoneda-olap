import Std

namespace Retrieval
variable {A D R : Type}

def same (ctx : R → A → Bool) (a b : A) := ∀ r, ctx r a = ctx r b

theorem same_equiv (ctx : R → A → Bool) : Equivalence (same ctx) where
  refl _ _ := rfl
  symm h r := (h r).symm
  trans h k r := (h r).trans (k r)

-- Equality of class labels, not threshold similarity, is the quotient relation.
def relabel (root : A → Nat) (x y : Nat) (a : A) :=
  if root a = y then x else root a

theorem quotient (root : A → Nat) : Equivalence (fun a b => root a = root b) where
  refl _ := rfl
  symm := Eq.symm
  trans := Eq.trans

theorem merge_coarsens (root : A → Nat) (x y : Nat) {a b : A} (h : root a = root b) :
    relabel root x y a = relabel root x y b := by simp [relabel, h]

-- ok is the undirected verified-edge relation. The invariant starts at singletons.
def clique (ok : A → A → Prop) (root : A → Nat) :=
  ∀ a b, a ≠ b → root a = root b → ok a b

theorem singletons (ok : Nat → Nat → Prop) : clique ok id :=
  fun _ _ ne eq => False.elim (ne eq)

theorem merge_clique {ok : A → A → Prop} {root : A → Nat} (x y : Nat)
    (sym : ∀ a b, ok a b → ok b a) (old : clique ok root)
    (cross : ∀ a b, root a = x → root b = y → ok a b) :
    clique ok (relabel root x y) := by
  intro a b ne eq
  unfold relabel at eq
  split at eq <;> split at eq
  · exact old a b ne (by solve_by_elim [Eq.trans, Eq.symm])
  · exact sym b a (cross b a eq.symm (by assumption))
  · exact cross a b eq (by assumption)
  · exact old a b ne eq

def extent (idx : A → D → Bool) (rel : A → A → Prop) (a : A) (d : D) :=
  ∃ b, rel a b ∧ idx b d = true

theorem invariant (idx : A → D → Bool) {rel : A → A → Prop} (e : Equivalence rel)
    {a b : A} (h : rel a b) (d : D) : extent idx rel a d ↔ extent idx rel b d := by
  constructor
  · rintro ⟨c, ac, hit⟩; exact ⟨c, e.trans (e.symm h) ac, hit⟩
  · rintro ⟨c, bc, hit⟩; exact ⟨c, e.trans h bc, hit⟩

theorem monotone (idx : A → D → Bool) {r s : A → A → Prop}
    (h : ∀ a b, r a b → s a b) (a : A) (d : D) : extent idx r a d → extent idx s a d := by
  rintro ⟨c, ac, hit⟩; exact ⟨c, h a c ac, hit⟩

-- Sections are predicates supported on document extents. Require agreement
-- on actual document overlaps, not merely shared class labels.
theorem glue (cover localSet : A → D → Prop)
    (compat : ∀ i j d, cover i d → cover j d → (localSet i d ↔ localSet j d)) :
    ∃ g : D → Prop, (∀ d, g d ↔ ∃ i, cover i d ∧ localSet i d) ∧
      (∀ i d, cover i d → (g d ↔ localSet i d)) ∧
      ∀ f : D → Prop, (∀ d, f d → ∃ i, cover i d) →
        (∀ i d, cover i d → (f d ↔ localSet i d)) → f = g := by
  refine ⟨fun d => ∃ i, cover i d ∧ localSet i d, fun _ => Iff.rfl, ?_, ?_⟩
  · intro i d hi
    constructor
    · rintro ⟨j, hj, h⟩; exact (compat j i d hj hi).mp h
    · exact fun h => ⟨i, hi, h⟩
  · intro f supported agrees
    funext d
    apply propext
    constructor
    · intro h
      obtain ⟨i, hi⟩ := supported d h
      exact ⟨i, hi, (agrees i d hi).mp h⟩
    · rintro ⟨i, hi, h⟩; exact (agrees i d hi).mpr h

-- Only with singleton postings (or an equivalent isolating vocabulary).
theorem realizable (n : Nat) (s : Nat → Bool) :
    ∃ xs : List Nat, ∀ d, d < n → xs.any (· == d) = s d := by
  refine ⟨(List.range n).filter s, ?_⟩
  intro d hd
  apply Bool.eq_iff_iff.mpr
  simp [List.any_eq_true, List.mem_filter, List.mem_range, hd]

example : ([0, 1, 2, 3] : List Nat).map (fun d => d == 0 || d == 2) =
    [true, false, true, false] := by decide

-- One query atom fixed; leaves carry its membership bit.
inductive Tree where
  | leaf (id : Nat) (hit : Bool)
  | node (l r : Tree)

def summary : Tree → Bool
  | .leaf _ h => h
  | .node l r => summary l || summary r

def scan : Tree → List Nat
  | .leaf i h => if h then [i] else []
  | .node l r => scan l ++ scan r

def prune : Tree → List Nat
  | .leaf i h => if h then [i] else []
  | .node l r => if summary l || summary r then prune l ++ prune r else []

theorem empty (t : Tree) : summary t = false → scan t = [] := by
  induction t with
  | leaf i h => cases h <;> simp [summary, scan]
  | node l r il ir =>
    simp only [summary, Bool.or_eq_false_iff, scan]
    rintro ⟨hl, hr⟩; simp [il hl, ir hr]

theorem exact_prune (t : Tree) : prune t = scan t := by
  induction t with
  | leaf i h => rfl
  | node l r il ir =>
    cases hl : summary l <;> cases hr : summary r
    · simp [prune, scan, hl, hr, empty l hl, empty r hr]
    all_goals simp [prune, scan, hl, hr, il, ir]

end Retrieval

namespace Tx
abbrev Store := Nat → Option String
inductive Edit where
  | insert (body : String)
  | update (body : String)
  | delete

def Edit.value : Edit → Option String
  | .insert b | .update b => some b
  | .delete => none

-- Newest first, including tombstones. Inserts already have fresh ids.
abbrev Log := List (Nat × Edit)
def read (snap : Store) : Log → Store
  | [], i => snap i
  | (j, e) :: rest, i => if i = j then e.value else read snap rest i

theorem own (s : Store) (w : Log) (j : Nat) (e : Edit) :
    read s ((j,e)::w) j = e.value := by simp [read]

theorem untouched (s : Store) (w : Log) (i : Nat) (h : i ∉ w.map Prod.fst) :
    read s w i = s i := by
  induction w with
  | nil => rfl
  | cons p w ih =>
    simp only [List.map_cons, List.mem_cons, not_or] at h
    simp [read, h.1, ih h.2]

-- Publication replays oldest first. Successful writer has a current base.
def replay (s : Store) (w : Log) :=
  w.foldr (fun p acc i => if p.1 = i then p.2.value else acc i) s

theorem replay_visible (s : Store) (w : Log) : replay s w = read s w := by
  induction w with
  | nil => rfl
  | cons p w ih =>
    funext i
    change (if p.1 = i then p.2.value else replay s w i) = _
    rw [ih]; simp [read, eq_comm]

def finish (s : Store) (w : Log) (commit : Bool) := if commit then replay s w else s

theorem rollback (s : Store) (w : Log) : finish s w false = s := rfl

-- One capture for the whole reader, not a new decision per key.
def capture (s : Store) (w : Log) (commit after : Bool) :=
  if after then finish s w commit else s

theorem pinned (s : Store) (w reader : Log) (commit : Bool) :
    read (capture s w commit false) reader = read s reader := rfl

theorem atomic (s : Store) (w : Log) (commit after : Bool) :
    capture s w commit after = s ∨
    (after = true ∧ commit = true ∧ capture s w commit after = read s w) := by
  cases after <;> cases commit <;> simp [capture, finish, replay_visible]

theorem published (s : Store) (w : Log) : capture s w true true = read s w :=
  replay_visible s w
end Tx
