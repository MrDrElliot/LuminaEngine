#include "UIRecorder.h"

#include "Containers/Algorithm.h"
#include "Core/Math/SIMD/VFloat8.h"
#include "Core/Math/SIMD/VInt8.h"
#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIPainter.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 kFewestPaintedToSplit = 24;
        constexpr uint32 kFewestItemsToSplit = 1024;
        constexpr uint32 kItemsPerJob = 128;
        constexpr uint32 kMostPlaces = 0xFFFF;
        // The soft edge of something that is not on whole pixels.
        constexpr float  kEdgeReach = 2.0f;
        // How many deviations of a blur can still be seen.
        constexpr float  kBlurReach = 3.0f;

        FVector2 RoundCorner(FVector2 Value) { return FVector2(Math::Round(Value.x), Math::Round(Value.y)); }

        FUIDrawTransform ToRows(const FMatrix4& M)
        {
            FUIDrawTransform Out;
            constexpr int32 kRows[] = { 0, 1, 3 };
            for (int32 Row = 0; Row < 3; ++Row)
            {
                Out.Rows[Row] = FVector4(M[0][kRows[Row]], M[1][kRows[Row]], M[3][kRows[Row]], 0.0f);
            }
            return Out;
        }

        bool Invert(const FUIDrawTransform& In, FUIDrawTransform& Out)
        {
            const FVector3 X(In.Rows[0].x, In.Rows[0].y, In.Rows[0].z);
            const FVector3 Y(In.Rows[1].x, In.Rows[1].y, In.Rows[1].z);
            const FVector3 W(In.Rows[2].x, In.Rows[2].y, In.Rows[2].z);
            const FVector3 First = Math::Cross(Y, W);
            const FVector3 Second = Math::Cross(W, X);
            const FVector3 Third = Math::Cross(X, Y);
            const float Scale = 1.0f / Math::Dot(X, First);
            for (int32 Row = 0; Row < 3; ++Row)
            {
                Out.Rows[Row] = FVector4(First[Row], Second[Row], Third[Row], 0.0f) * Scale;
            }
            return std::isfinite(Scale);
        }

        FVector4 NoBounds() { return FVector4(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX); }

        FVector4 JoinBounds(const FVector4& A, const FVector4& B)
        {
            return FVector4(Math::Min(A.x, B.x), Math::Min(A.y, B.y), Math::Max(A.z, B.z), Math::Max(A.w, B.w));
        }

        FVector4 CutBounds(const FVector4& A, const FVector4& B)
        {
            return FVector4(Math::Max(A.x, B.x), Math::Max(A.y, B.y), Math::Min(A.z, B.z), Math::Min(A.w, B.w));
        }

        bool IsEmptyBounds(const FVector4& Bounds) { return Bounds.x >= Bounds.z || Bounds.y >= Bounds.w; }

        FVector4 MoveBounds(const FVector4& Bounds, const FUIDrawTransform& Transform)
        {
            FVector4 Out = NoBounds();
            for (int32 Corner = 0; Corner < 4; ++Corner)
            {
                const FVector4 Point((Corner & 1) != 0 ? Bounds.z : Bounds.x, (Corner & 2) != 0 ? Bounds.w : Bounds.y, 1.0f, 0.0f);
                const float W = Math::Dot(Transform.Rows[2], Point);
                if (W <= FLT_EPSILON)
                {
                    // A corner behind the viewer may show anywhere.
                    return FVector4(-FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX);
                }
                const FVector2 At = FVector2(Math::Dot(Transform.Rows[0], Point), Math::Dot(Transform.Rows[1], Point)) / W;
                Out = JoinBounds(Out, FVector4(At.x, At.y, At.x, At.y));
            }
            return Out;
        }

        // Resolves the lengths, leaves out filters without effect and returns how far they reach past what they are applied to.
        FVector4 AddFilters(const FUIFilterList* List, const FUIUnits& Units, FUIDrawList& Out, FUICommand& Command)
        {
            Command.FirstFilter = uint32(Out.Filters.Num());
            FVector4 Reach(0.0f, 0.0f, 0.0f, 0.0f);
            for (int32 Index = 0; List && Index < List->Filters.Num(); ++Index)
            {
                const FUIFilter& Filter = List->Filters[Index];
                FUIDrawFilter Resolved;
                Resolved.Kind = Filter.Kind;
                Resolved.Value = Filter.Value;
                Resolved.Sigma = Units.Length(Filter.Sigma);
                Resolved.Color = Filter.Color;
                const bool bSpreads = Filter.Kind == EUIFilter::Blur || Filter.Kind == EUIFilter::DropShadow;
                if (Filter.Kind == EUIFilter::DropShadow)
                {
                    Resolved.Offset = FVector2(Units.Length(Filter.OffsetX), Units.Length(Filter.OffsetY));
                }
                if (Filter.Kind == EUIFilter::Blur && Resolved.Sigma <= 0.0f)
                {
                    continue;
                }
                Out.Filters.Add(Resolved);
                if (bSpreads)
                {
                    const float Blur = kBlurReach * Resolved.Sigma;
                    Reach.x += Math::Max(Blur - Resolved.Offset.x, 0.0f);
                    Reach.y += Math::Max(Blur - Resolved.Offset.y, 0.0f);
                    Reach.z += Math::Max(Blur + Resolved.Offset.x, 0.0f);
                    Reach.w += Math::Max(Blur + Resolved.Offset.y, 0.0f);
                }
            }
            Command.NumFilters = uint32(Out.Filters.Num()) - Command.FirstFilter;
            return Reach;
        }

        FVector4 GrowBounds(const FVector4& Bounds, const FVector4& Reach)
        {
            return IsEmptyBounds(Bounds) ? Bounds : FVector4(Bounds.x - Reach.x, Bounds.y - Reach.y, Bounds.z + Reach.z, Bounds.w + Reach.w);
        }

        template<typename... T>
        void AddToHash(uint64& Hash, const T&... Values)
        {
            ((Hash = (Hash ^ Containers::HashBytes(&Values, sizeof(Values))) * 0x9E3779B97F4A7C15ull), ...);
        }

        FVector4 ToWholePixels(const FVector4& Bounds, FVector2 Size)
        {
            const FVector4 Cut = CutBounds(Bounds, FVector4(0.0f, 0.0f, Size.x, Size.y));
            return FVector4(std::floor(Cut.x), std::floor(Cut.y), std::ceil(Cut.z), std::ceil(Cut.w));
        }

        // How many times as large as laid out an element has to be made to look sharp, in steps so that one growing is not made anew all the time.
        float FindDetail(const FUIElement& Element, float OfPicture)
        {
            const FUITransformState* State = Element.Transform;
            if (!(Element.bText || Element.Control || Element.Style.Paint.Decorators) || (!State && OfPicture <= 1.0f))
            {
                return 1.0f;
            }
            constexpr float kSteps[] = { 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f };
            constexpr float kStretch = 1.1f;
            float Scale = OfPicture;
            if (State)
            {
                const FMatrix4& M = State->Matrix;
                const float Depth = Math::Abs(M[0][3] * Element.Absolute.x + M[1][3] * Element.Absolute.y + M[3][3]);
                Scale *= Math::Sqrt(Math::Max(M[0][0] * M[0][0] + M[0][1] * M[0][1], M[1][0] * M[1][0] + M[1][1] * M[1][1])) / Math::Max(Depth, FLT_EPSILON);
            }
            const float* Step = Algo::FindIf(kSteps, [&](float Entry) { return Scale <= Entry * kStretch; });
            return Step != std::end(kSteps) ? *Step : kSteps[std::size(kSteps) - 1];
        }

        bool DrawsAnything(const FUIElement& Element)
        {
            if (Element.bText)
            {
                return !Element.Lines.IsEmpty();
            }
            const FUIPaintStyle& Style = Element.Style.Paint;
            const float* Border = Element.Box.Border;
            return Style.Background.A > 0 || Style.Decorators || Style.BoxShadow || Style.MaskImage || Element.Control
                || Border[0] > 0.0f || Border[1] > 0.0f || Border[2] > 0.0f || Border[3] > 0.0f;
        }
    }

    void FUIDrawList::Reset()
    {
        Quads.Reset();
        Extras.Reset();
        Transforms.Reset();
        Clips.Reset();
        Masks.Reset();
        Filters.Reset();
        Commands.Reset();
    }

    void FUIRecorder::Record(FUIContext& Context, FUIDrawList& Out)
    {
        LUMINA_PROFILE_SECTION("UI::Record");
        do
        {
            {
                const FUIStepTimer Timer(Context.Trace.Get(), EUIStep::Gather);
                Gather(Context, Out);
            }
            const FUIStepTimer Timer(Context.Trace.Get(), EUIStep::Paint);
            Paint(Context);
        }
        while (Context.LoadMissingImages());
        const FUIStepTimer Timer(Context.Trace.Get(), EUIStep::Build);
        MakeCommands(Out);
        Copy(Out);
    }

    void FUIRecorder::Gather(FUIContext& Context, FUIDrawList& Out)
    {
        LUMINA_PROFILE_SECTION("UI::Gather");
        Items.Reset();
        Steps.Reset();
        Unpainted.Reset();
        Transforms.Reset();
        LastTransform = nullptr;
        LastTransformIndex = 0;
        Out.Reset();
        Out.Size = Context.Size;
        Out.Transforms.AddDefaultedGetRef();
        TVector<FUIDocument*> Visible;
        Context.GatherVisible(Visible);
        for (FUIDocument* Document : Visible)
        {
            FirstClip = uint32(Out.Clips.Num());
            const uint32 FirstMask = uint32(Out.Masks.Num());
            for (const FUIClipArea& Area : Document->Clips)
            {
                Out.Clips.Add({ Area.Rect, FirstMask + uint32(Area.FirstMask), uint32(Area.NumMasks) });
            }
            for (const FUIClipMask& Mask : Document->ClipMasks)
            {
                AddMask(Mask, Out);
            }
            GatherStack(*Document->Root, Out);
            Document->bPaintDirty = false;
        }
    }

    void FUIRecorder::AddMask(const FUIClipMask& Mask, FUIDrawList& Out)
    {
        FUIDrawMask& Added = Out.Masks.AddDefaultedGetRef();
        Added.Center = Mask.Center;
        Added.HalfSize = Mask.HalfSize;
        Added.Radius = FVector4(Mask.Radius[0], Mask.Radius[1], Mask.Radius[2], Mask.Radius[3]);
        if (Mask.Transform && !Invert(ToRows(Mask.Transform->Matrix), Added.Inverse))
        {
            Added.Inverse = FUIDrawTransform();
            Added.HalfSize = FVector2(-1.0f, -1.0f);
        }
    }

    uint32 FUIRecorder::AddBackdropClip(FUIElement& Element, uint32 Outer, FUIDrawList& Out)
    {
        FUIDrawClip Clip = Out.Clips[int32(Outer)];
        const int32 First = Out.Masks.Num();
        for (uint32 Index = 0; Index < Clip.NumMasks; ++Index)
        {
            Out.Masks.Add(FUIDrawMask(Out.Masks[int32(Clip.FirstMask + Index)]));
        }
        FUIClipMask Mask;
        FVector2 Corner;
        FVector2 Size;
        UIPlacement::SnapArea(Element, EUIBoxArea::Border, Corner, Size);
        UIPlacement::FindRadii(Element, EUIBoxArea::Border, Size, Mask.Radius);
        Mask.HalfSize = Size * 0.5f;
        Mask.Center = Corner + Mask.HalfSize;
        Mask.Transform = Element.Transform;
        AddMask(Mask, Out);
        Clip.FirstMask = uint32(First);
        Clip.NumMasks += 1;
        Out.Clips.Add(Clip);
        return uint32(Out.Clips.Num()) - 1;
    }

    bool FUIRecorder::FindTransform(const FUITransformState* State, FUIDrawList& Out, uint32& OutIndex)
    {
        OutIndex = 0;
        if (!State)
        {
            return true;
        }
        if (!State->bInvertible)
        {
            return false;
        }
        if (State != LastTransform)
        {
            LastTransform = State;
            const uint32* Known = Transforms.Find(State);
            LastTransformIndex = Known ? *Known : uint32(Out.Transforms.Num());
            if (!Known)
            {
                Transforms[State] = LastTransformIndex;
                Out.Transforms.Add(ToRows(State->Matrix));
            }
        }
        OutIndex = LastTransformIndex;
        return OutIndex <= kMostPlaces;
    }

    bool FUIRecorder::IsInSight(const FUIElement& Element, const FUIDrawList& Out) const
    {
        const FVector4 Room = CutBounds(Out.Clips[int32(FirstClip) + Element.Clip].Rect, FVector4(0.0f, 0.0f, Out.Size.x, Out.Size.y));
        if (IsEmptyBounds(Room))
        {
            return false;
        }
        if (Element.Transform || Element.ExtraBoxes.Num() > 0)
        {
            return true;
        }
        if (Element.bText)
        {
            // Effects and slanted letters stay within the height of a letter around it.
            const float Size = Element.Parent->Style.Font.Size;
            const float Top = Element.Absolute.y + Element.Lines[0].Position.y - 2.0f * Size;
            const float Bottom = Element.Absolute.y + Element.Lines.Last().Position.y + 2.0f * Size;
            return Top < Room.w && Bottom > Room.y;
        }
        FVector4 Bounds(Element.Absolute.x, Element.Absolute.y, Element.Absolute.x, Element.Absolute.y);
        const FVector2 Size = Element.Box.BorderSize();
        Bounds.z += Size.x;
        Bounds.w += Size.y;
        if (const FUIBoxShadowList* Shadows = Element.Style.Paint.BoxShadow.Get())
        {
            const FUIUnits Units = Element.Units();
            const FVector4 Box = Bounds;
            for (const FUIBoxShadow& Shadow : Shadows->Shadows)
            {
                const float Reach = 0.5f * kBlurReach * Units.Length(Shadow.Blur) + Math::Max(Units.Length(Shadow.Spread), 0.0f);
                const FVector2 Offset(Units.Length(Shadow.OffsetX), Units.Length(Shadow.OffsetY));
                Bounds = JoinBounds(Bounds, FVector4(Box.x + Offset.x - Reach, Box.y + Offset.y - Reach, Box.z + Offset.x + Reach, Box.w + Offset.y + Reach));
            }
        }
        // Whatever touches a pixel counts, since corners were not rounded here.
        return Bounds.x - 1.0f < Room.z && Bounds.z + 1.0f > Room.x && Bounds.y - 1.0f < Room.w && Bounds.w + 1.0f > Room.y;
    }

    void FUIRecorder::GatherElement(FUIElement& Element, FUIDrawList& Out)
    {
        const float Opacity = (Element.bText ? *Element.Parent : Element).Style.Ink.Opacity;
        uint32 Transform;
        const uint32 Clip = FirstClip + uint32(Element.Clip);
        if (Opacity <= 0.0f || !DrawsAnything(Element) || !IsInSight(Element, Out) || !FindTransform(Element.Transform, Out, Transform) || Clip > kMostPlaces)
        {
            return;
        }
        const float ElementDetail = FindDetail(Element, Detail);
        if (!Element.Paint)
        {
            Element.Paint = MakeUnique<FUIPaintCache>();
            Element.bPaintDirty = true;
        }
        if (Element.bPaintDirty || Element.Paint->Detail != ElementDetail)
        {
            Element.Paint->Detail = ElementDetail;
            Unpainted.Add(&Element);
        }
        Items.Add({ &Element, Transform | Clip << 16 });
    }

    void FUIRecorder::GatherStack(FUIElement& Element, FUIDrawList& Out)
    {
        const FUIPaintStyle& Style = Element.Style.Paint;
        const bool bLayer = Style.NeedsLayer();
        const uint32 Clip = FirstClip + uint32(Element.Clip);
        const int32 ItemsBefore = Items.Num();
        if (bLayer)
        {
            Steps.Add({ EUICommand::PushLayer, &Element, ItemsBefore, Clip });
        }
        if (Style.BackdropFilter && Element.Style.Ink.Opacity > 0.0f)
        {
            Steps.Add({ EUICommand::Backdrop, &Element, ItemsBefore, AddBackdropClip(Element, Clip, Out) });
        }
        GatherElement(Element, Out);
        for (FUIElement* Entry : Element.Stacking)
        {
            Entry->bOwnStack ? GatherStack(*Entry, Out) : GatherElement(*Entry, Out);
        }
        if (bLayer)
        {
            if (Items.Num() == ItemsBefore)
            {
                while (Steps.Last().Element != &Element || Steps.Last().Kind != EUICommand::PushLayer)
                {
                    Steps.Pop();
                }
                Steps.Pop();
                return;
            }
            Steps.Add({ EUICommand::PopLayer, &Element, Items.Num(), Clip });
            if (Style.MaskImage)
            {
                uint32 Transform;
                std::ignore = FindTransform(Element.Transform, Out, Transform);
                // The mask is as large as it is drawn, whatever limits the element.
                Items.Add({ &Element, Transform | FirstClip << 16, uint32(-1) });
                if (Element.bPaintDirty || !Element.Paint)
                {
                    Unpainted.AddUnique(&Element);
                }
            }
        }
    }

    void FUIRecorder::Paint(FUIContext& Context)
    {
        LUMINA_PROFILE_SECTION("UI::Paint");
        Jobs::ParallelForOrSerial(uint32(Unpainted.Num()), kFewestPaintedToSplit, [&](uint32 Index)
        {
            FUIElement& Element = *Unpainted[int32(Index)];
            const FUIWorkTimer Timer(Context.Trace.Get(), Element, EUIWork::Paint);
            if (!Element.Paint)
            {
                Element.Paint = MakeUnique<FUIPaintCache>();
            }
            Element.bPaintDirty = false;
            Element.Paint->Version = Context.Resources.NumPainted.fetch_add(1, Atomic::MemoryOrderRelaxed) + 1;
            FUIPainter(Element, *Element.Paint).PaintElement();
        }, 8);
    }

    uint64 FUIRecorder::HashItem(const FItem& Item, const FUIDrawList& Out)
    {
        uint64 Hash = Item.Element->Paint->Version;
        AddToHash(Hash, RoundCorner(Item.Element->Absolute), Item.From);
        if (const uint32 Transform = Item.Place & kMostPlaces; Transform != 0)
        {
            AddToHash(Hash, Out.Transforms[int32(Transform)]);
        }
        HashClip(Hash, Item.Place >> 16, Out);
        return Hash;
    }

    void FUIRecorder::HashClip(uint64& Hash, uint32 Clip, const FUIDrawList& Out)
    {
        const FUIDrawClip& Area = Out.Clips[int32(Clip)];
        AddToHash(Hash, Area.Rect);
        for (uint32 Mask = 0; Mask < Area.NumMasks; ++Mask)
        {
            AddToHash(Hash, Out.Masks[int32(Area.FirstMask + Mask)]);
        }
    }

    void FUIRecorder::MakeCommands(FUIDrawList& Out)
    {
        struct FLayer
        {
            int32    Command = -1;
            uint32   FirstQuad = 0;
            FVector4 Bounds = NoBounds();
            uint64   Key = 0;
            bool     bStill = true;
        };
        TVector<FLayer, 8> Layers;
        uint32 NumQuads = 0;
        uint32 NumExtras = 1;
        uint32 FirstUndrawn = 0;
        const auto Place = [&](FItem& Item)
        {
            const FUIPaintCache& Paint = *Item.Element->Paint;
            const bool bMask = Item.From != 0;
            Item.From = bMask ? uint32(Paint.NumShown()) : 0;
            Item.Count = bMask ? uint32(Paint.NumMasks) : uint32(Paint.NumShown());
            Item.First = NumQuads;
            Item.FirstExtra = NumExtras;
            NumQuads += Item.Count;
            NumExtras += Item.Count > 0 ? uint32(Paint.Extras.Num()) : 0;
        };
        const auto Flush = [&]
        {
            if (NumQuads > FirstUndrawn)
            {
                FUICommand& Command = Out.Commands.AddDefaultedGetRef();
                Command.First = FirstUndrawn;
                Command.Count = NumQuads - FirstUndrawn;
            }
            FirstUndrawn = NumQuads;
        };

        int32 Next = 0;
        for (int32 StepIndex = 0; StepIndex <= Steps.Num(); ++StepIndex)
        {
            const int32 End = StepIndex < Steps.Num() ? Steps[StepIndex].ItemsBefore : Items.Num();
            for (; Next < End; ++Next)
            {
                FItem& Item = Items[Next];
                Place(Item);
                if (!Layers.IsEmpty() && Item.Count > 0)
                {
                    const FVector2 Corner = RoundCorner(Item.Element->Absolute);
                    FVector4 Bounds = Item.Element->Paint->Bounds + FVector4(Corner.x, Corner.y, Corner.x, Corner.y);
                    const uint32 Transform = Item.Place & kMostPlaces;
                    Bounds = Transform != 0 ? GrowBounds(MoveBounds(Bounds, Out.Transforms[int32(Transform)]), FVector4(kEdgeReach, kEdgeReach, kEdgeReach, kEdgeReach)) : Bounds;
                    Bounds = CutBounds(Bounds, Out.Clips[int32(Item.Place >> 16)].Rect);
                    Layers.Last().Bounds = IsEmptyBounds(Bounds) ? Layers.Last().Bounds : JoinBounds(Layers.Last().Bounds, Bounds);
                    AddToHash(Layers.Last().Key, HashItem(Item, Out));
                }
            }
            if (StepIndex == Steps.Num())
            {
                break;
            }
            Flush();
            const FStep& Step = Steps[StepIndex];
            const FUIUnits Units = Step.Element->Units();
            FUICommand Command;
            Command.Kind = Step.Kind;
            Command.Clip = Step.Clip;
            switch (Step.Kind)
            {
            case EUICommand::PushLayer:
                Layers.Add({ .Command = Out.Commands.Num(), .FirstQuad = NumQuads });
                break;
            case EUICommand::Backdrop:
            {
                std::ignore = AddFilters(Step.Element->Style.Paint.BackdropFilter.Get(), Units, Out, Command);
                FVector2 Corner;
                FVector2 Size;
                UIPlacement::SnapArea(*Step.Element, EUIBoxArea::Border, Corner, Size);
                FVector4 Bounds(Corner.x, Corner.y, Corner.x + Size.x, Corner.y + Size.y);
                if (Step.Element->Transform)
                {
                    Bounds = MoveBounds(Bounds, ToRows(Step.Element->Transform->Matrix));
                }
                Bounds = CutBounds(Bounds, Out.Clips[int32(Step.Clip)].Rect);
                Command.Region = ToWholePixels(Bounds, Out.Size);
                Command.Opacity = Math::Min(Step.Element->Style.Ink.Opacity, 1.0f);
                Command.bBelow = !Layers.IsEmpty() && Layers.Last().Command == Out.Commands.Num() - 1;
                if (IsEmptyBounds(Command.Region))
                {
                    continue;
                }
                if (!Layers.IsEmpty())
                {
                    Layers.Last().Bounds = JoinBounds(Layers.Last().Bounds, Bounds);
                    Layers.Last().bStill = false;
                }
                break;
            }
            case EUICommand::PopLayer:
            {
                FLayer Layer = Layers.Last();
                Layers.Pop();
                const FUIPaintStyle& Style = Step.Element->Style.Paint;
                const FVector4 Reach = AddFilters(Style.Filter.Get(), Units, Out, Command);
                const FVector4 Room = Out.Clips[int32(Step.Clip)].Rect;
                const FVector4 Bounds = CutBounds(GrowBounds(Layer.Bounds, Reach), Room);
                Command.Region = ToWholePixels(Bounds, Out.Size);
                Command.Blend = Style.Blend;
                if (Style.MaskImage)
                {
                    FItem& Mask = Items[Next++];
                    Place(Mask);
                    Command.First = Mask.First;
                    Command.Count = Mask.Count;
                    FirstUndrawn = NumQuads;
                    AddToHash(Layer.Key, HashItem(Mask, Out));
                }
                for (uint32 Index = 0; Index < Command.NumFilters; ++Index)
                {
                    const FUIDrawFilter& Filter = Out.Filters[int32(Command.FirstFilter + Index)];
                    AddToHash(Layer.Key, Filter.Kind, Filter.Value, Filter.Sigma, Filter.Offset, Filter.Color);
                }
                if (!Layers.IsEmpty() && !IsEmptyBounds(Bounds))
                {
                    FLayer& Outer = Layers.Last();
                    Outer.Bounds = JoinBounds(Outer.Bounds, Bounds);
                    Outer.bStill &= Layer.bStill;
                    AddToHash(Outer.Key, Layer.Key, Command.Blend);
                    HashClip(Outer.Key, Step.Clip, Out);
                }
                if (Command.NumFilters == 0 && !Style.MaskImage && NumQuads == Layer.FirstQuad + 1 && Out.Commands.Num() == Layer.Command + 2)
                {
                    // One quad blends with the page just as well without a layer in between.
                    Out.Commands.Last().Blend = Command.Blend;
                    Out.Commands.RemoveAt(Layer.Command);
                    continue;
                }
                FUICommand& Push = Out.Commands[Layer.Command];
                // What a clip area hides still shows through a blur.
                const float Most = Math::Max(Math::Max(Reach.x, Reach.y), Math::Max(Reach.z, Reach.w));
                Push.Region = ToWholePixels(CutBounds(Layer.Bounds, FVector4(Room.x - Most, Room.y - Most, Room.z + Most, Room.w + Most)), Out.Size);
                Push.First = uint32(Out.Commands.Num());
                AddToHash(Layer.Key, Push.Region, Command.Region);
                Push.Key = Layer.bStill ? Math::Max<uint64>(Layer.Key, 1) : 0;
                break;
            }
            case EUICommand::Draw: break;
            }
            Out.Commands.Add(Command);
        }
        Flush();
        Out.Quads.SetNum(int32(NumQuads));
        Out.Extras.SetNum(int32(NumExtras));
    }

    void FUIRecorder::Copy(FUIDrawList& Out)
    {
        LUMINA_PROFILE_SECTION("UI::Copy");
        FUIQuad* Quads = Out.Quads.GetData();
        FVector4* Extras = Out.Extras.GetData();
        Jobs::ParallelForOrSerial(uint32(Items.Num()), kFewestItemsToSplit, [&](uint32 Index)
        {
            const FItem& Item = Items[int32(Index)];
            if (Item.Count == 0)
            {
                return;
            }
            const FUIPaintCache& Paint = *Item.Element->Paint;
            const FVector2 Corner = RoundCorner(Item.Element->Absolute);
            const __m256 Move = _mm256_setr_ps(Corner.x, Corner.y, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
            // The first extra value of an element counts as one, and zero has to stay zero.
            const __m256i Rebase = _mm256_setr_epi32(0, 0, 0, 0, int32(Item.FirstExtra - 1), 0, 0, 0);
            const __m256i Place = _mm256_setr_epi32(0, 0, 0, 0, 0, int32(Item.Place), 0, 0);
            const FUIQuad* From = Paint.Quads.GetData() + Item.From;
            for (uint32 Quad = 0; Quad < Item.Count; ++Quad)
            {
                const float* Source = reinterpret_cast<const float*>(From + Quad);
                float* Target = reinterpret_cast<float*>(Quads + Item.First + Quad);
                const __m256i Rest = _mm256_castps_si256(_mm256_loadu_ps(Source + 8));
                const __m256i Unused = _mm256_cmpeq_epi32(Rest, _mm256_setzero_si256());
                const __m256i Moved = _mm256_add_epi32(Rest, _mm256_andnot_si256(Unused, Rebase));
                _mm256_storeu_ps(Target, _mm256_add_ps(_mm256_loadu_ps(Source), Move));
                _mm256_storeu_ps(Target + 8, _mm256_castsi256_ps(_mm256_or_si256(Moved, Place)));
            }
            if (Paint.Extras.Num() > 0)
            {
                Memory::Memcpy(Extras + Item.FirstExtra, Paint.Extras.GetData(), size_t(Paint.Extras.Num()) * sizeof(FVector4));
            }
        }, kItemsPerJob);
    }
}
