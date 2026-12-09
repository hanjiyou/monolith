#pragma once

// Coordinate-only dataflow layout. No UObject, Slate, or asset mutations here;
// the editor adapter supplies measured sizes and pin locations. Keeping this
// core independent also permits testing against exported graphs without an
// editor restart or a second implementation of the algorithm.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace MonolithDataflowLayout
{
struct Node
{
    double Width = 0, Height = 0;
    int Layer = 0;
};
struct Edge
{
    int From = 0, To = 0;
    double Weight = 1;
    double FromX = 0, FromY = 0, ToX = 0, ToY = 0;
};
struct Point { double X = 0, Y = 0; };
struct Result
{
    std::vector<Point> Positions;
    std::vector<int> Layers;
    int Crossings = 0;
    int LongEdges = 0;
};

inline double Orientation(Point A, Point B, Point C)
{
    return (B.X-A.X)*(C.Y-A.Y)-(B.Y-A.Y)*(C.X-A.X);
}
inline bool Crosses(Point A, Point B, Point C, Point D)
{
    return Orientation(A,B,C)*Orientation(A,B,D) < 0 &&
           Orientation(C,D,A)*Orientation(C,D,B) < 0;
}

inline Result Arrange(std::vector<Node> Nodes, const std::vector<Edge>& Edges,
                      double HorizontalSpacing, double VerticalSpacing)
{
    Result Output;
    const int Count = static_cast<int>(Nodes.size());
    Output.Positions.resize(Count);
    if (!Count) return Output;
    std::vector<std::vector<int>> In(Count), Out(Count);
    for (int I=0; I<static_cast<int>(Edges.size()); ++I)
    {
        In[Edges[I].To].push_back(I);
        Out[Edges[I].From].push_back(I);
    }
    for (int I=0; I<Count; ++I)
        if (In[I].empty() && Out[I].size()==1 && Edges[Out[I][0]].Weight<5)
            Nodes[I].Layer=std::max(0,Nodes[Edges[Out[I][0]].To].Layer-1);
    // Discover local feeder branches from the strong pose/exec flow. A data
    // node belongs to a branch only if every consumer reaches the same leaf;
    // shared reads remain single, unowned nodes outside those local branches.
    std::vector<int> FlowIn(Count,0),FlowOut(Count,0),LeafOrder(Count,-1),Branch(Count,-2);
    for (const Edge& E : Edges) if (E.Weight>=5) {++FlowIn[E.To];++FlowOut[E.From];}
    int NextLeaf=0;
    std::vector<bool> Visited(Count,false);
    auto VisitFlow=[&](auto&& Self,int I)->void
    {
        if (Visited[I]) return;Visited[I]=true;
        std::vector<int> Parents;
        for (int EI : In[I]) if (Edges[EI].Weight>=5) Parents.push_back(EI);
        std::stable_sort(Parents.begin(),Parents.end(),[&](int A,int B){return Edges[A].ToY<Edges[B].ToY;});
        if (Parents.empty() && FlowOut[I]) LeafOrder[I]=NextLeaf++;
        for (int EI : Parents) Self(Self,Edges[EI].From);
    };
    for (int I=0; I<Count; ++I) if (FlowIn[I] && !FlowOut[I]) VisitFlow(VisitFlow,I);
    auto FindBranch=[&](auto&& Self,int I)->int
    {
        if (Branch[I]!=-2) return Branch[I];
        if (LeafOrder[I]>=0) return Branch[I]=LeafOrder[I];
        Branch[I]=-1;
        if (FlowIn[I] || FlowOut[I] || Out[I].empty()) return -1;
        int Owner=-2;
        for (int EI : Out[I])
        {
            const int Other=Self(Self,Edges[EI].To);
            if (Other<0 || (Owner!=-2 && Owner!=Other)) return -1;
            Owner=Other;
        }
        return Branch[I]=Owner;
    };
    for (int I=0; I<Count; ++I) FindBranch(FindBranch,I);
    int LastLayer = 0;
    std::vector<double> Heights;
    for (const Node& N : Nodes)
    {
        LastLayer = std::max(LastLayer,N.Layer);
        Heights.push_back(N.Height);
    }
    std::sort(Heights.begin(),Heights.end());
    const double Unit = Heights[Count/2]+VerticalSpacing;

    // A late-scheduled parameter must not force every sibling into one very
    // tall column. Use spare legal columns, retaining every dependency order.
    // This moves coordinates only; it does not copy a shared property read.
    std::vector<double> Loads(LastLayer+1,0);
    for (const Node& N : Nodes) Loads[N.Layer] += N.Height+VerticalSpacing;
    const double TargetLoad = std::max(1440.0,18*Unit);
    for (int Pass=0; Pass<4; ++Pass)
    {
        bool Changed = false;
        for (int I=Count-1; I>=0; --I)
        {
            Node& N = Nodes[I];
            if (Loads[N.Layer] <= TargetLoad) continue;
            // Keep shared sources at their consumer-scheduled rank. Pulling
            // them into the first column crowds unrelated buses together.
            if (Out[I].size()>1) continue;
            if (In[I].empty() && Out[I].size()==1) continue;
            int First = 0, Last = LastLayer;
            for (int EI : In[I]) First = std::max(First,Nodes[Edges[EI].From].Layer+1);
            for (int EI : Out[I]) Last = std::min(Last,Nodes[Edges[EI].To].Layer-1);
            int Best = N.Layer;
            double BestLoad = Loads[N.Layer];
            for (int L=First; L<=Last; ++L)
            {
                const double Candidate = Loads[L]+N.Height+VerticalSpacing;
                if (L != N.Layer && Candidate+VerticalSpacing < BestLoad)
                { Best=L; BestLoad=Candidate; }
            }
            if (Best != N.Layer)
            {
                Loads[N.Layer] -= N.Height+VerticalSpacing;
                Loads[Best] += N.Height+VerticalSpacing;
                N.Layer=Best; Changed=true;
            }
        }
        if (!Changed) break;
    }

    // If dependency deadlines leave an overfull column, split that column.
    // Shift every later rank together, so both halves remain strictly before
    // their consumers. Related branches are kept consecutive by consumer pin.
    for (int Split=0; Split<std::max(3,Count/25); ++Split)
    {
        Loads.assign(LastLayer+1,0);
        for (const Node& N : Nodes) Loads[N.Layer]+=N.Height+VerticalSpacing;
        const int L=static_cast<int>(std::max_element(Loads.begin(),Loads.end())-Loads.begin());
        if (Loads[L]<=TargetLoad) break;
        std::vector<int> Members;
        for (int I=0; I<Count; ++I) if (Nodes[I].Layer==L) Members.push_back(I);
        if (Members.size()<2) break;
        auto ConsumerKey=[&](int I)
        {
            if (Branch[I]>=0) return Branch[I]*10000.0;
            double Key=I;
            if (!Out[I].empty())
            {
                Key=1e30;
                for (int EI : Out[I]) Key=std::min(Key,Edges[EI].To*10000.0+Edges[EI].ToY);
            }
            return Key;
        };
        std::stable_sort(Members.begin(),Members.end(),[&](int A,int B){return ConsumerKey(A)<ConsumerKey(B);});
        for (Node& N : Nodes) if (N.Layer>L) ++N.Layer;
        double Used=0;
        for (int I : Members)
        {
            if (Used>=Loads[L]/2) ++Nodes[I].Layer;
            Used+=Nodes[I].Height+VerticalSpacing;
        }
        ++LastLayer;
    }

    std::vector<std::vector<int>> Layers(LastLayer+1);
    std::vector<double> ColumnX(LastLayer+1,0);
    std::vector<double> ColumnWidth(LastLayer+1,0);
    for (int I=0; I<Count; ++I) Layers[Nodes[I].Layer].push_back(I);
    double X=0;
    for (int L=0; L<=LastLayer; ++L)
    {
        ColumnX[L]=X;
        double Width=0;
        for (int I : Layers[L]) Width=std::max(Width,Nodes[I].Width);
        ColumnWidth[L]=Width;
        X+=std::max(HorizontalSpacing,Width+80);
    }

    // Seed branch order from the consumers' INPUT PIN order, rather than the
    // order in which variable/math nodes happened to be created in the graph.
    std::vector<double> Priority(Count,0);
    for (int I=0; I<Count; ++I) Priority[I]=I*Unit;
    for (int L=LastLayer; L>=0; --L)
        for (int I : Layers[L])
            if (!Out[I].empty())
            {
                double Sum=0, Weight=0;
                for (int EI : Out[I])
                {
                    const Edge& E=Edges[EI];
                    Sum+=(Priority[E.To]+E.ToY)*E.Weight;
                    Weight+=E.Weight;
                }
                Priority[I]=Sum/Weight;
            }
    if (NextLeaf>1)
    {
        for (int I=0; I<Count; ++I) if (Branch[I]>=0) Priority[I]=(Branch[I]+.5)*1000;
        for (int L=0; L<=LastLayer; ++L)
            for (int I : Layers[L]) if (FlowIn[I])
            {
                double Sum=0;int N=0;
                for (int EI : In[I]) if (Edges[EI].Weight>=5) {Sum+=Priority[Edges[EI].From];++N;}
                if (N) Priority[I]=Sum/N;
            }
        for (int L=LastLayer; L>=0; --L)
            for (int I : Layers[L]) if (Branch[I]<0 && !FlowIn[I] && !FlowOut[I] && !Out[I].empty())
            {
                double Sum=0;for (int EI : Out[I]) Sum+=Priority[Edges[EI].To];
                Priority[I]=Sum/Out[I].size();
            }
    }
    // Split long edges into temporary ordering vertices, never graph nodes.
    // Each crossed column now sees the dependency during crossing reduction.
    // Without this step, two remote consumers can silently invert branches.
    struct OrderEdge { int From,To; double Weight,FromPort,ToPort; };
    std::vector<int> VertexLayer;
    std::vector<double> Order;
    std::vector<std::vector<int>> OrderLayers(LastLayer+1),OrderIn,OrderOut;
    std::vector<OrderEdge> OrderEdges;
    for (int I=0; I<Count; ++I)
    {
        VertexLayer.push_back(Nodes[I].Layer); Order.push_back(Priority[I]);
        OrderLayers[Nodes[I].Layer].push_back(I); OrderIn.emplace_back();OrderOut.emplace_back();
    }
    auto AddOrderEdge=[&](int A,int B,double W,double PA,double PB)
    {
        const int EI=static_cast<int>(OrderEdges.size());
        OrderEdges.push_back({A,B,W,PA,PB});OrderOut[A].push_back(EI);OrderIn[B].push_back(EI);
    };
    for (const Edge& E : Edges)
    {
        int Previous=E.From;
        for (int L=Nodes[E.From].Layer+1; L<Nodes[E.To].Layer; ++L)
        {
            const int V=static_cast<int>(Order.size());
            VertexLayer.push_back(L);Order.push_back(Priority[E.To]+E.ToY);
            OrderLayers[L].push_back(V);OrderIn.emplace_back();OrderOut.emplace_back();
            AddOrderEdge(Previous,V,E.Weight,Previous==E.From?E.FromY/Nodes[E.From].Height-.5:0,0);
            Previous=V;
        }
        AddOrderEdge(Previous,E.To,E.Weight,Previous==E.From?E.FromY/Nodes[E.From].Height-.5:0,E.ToY/Nodes[E.To].Height-.5);
    }
    auto UpdateOrder=[&]()
    {
        for (const auto& Layer : OrderLayers)
            for (int J=0; J<static_cast<int>(Layer.size()); ++J) Order[Layer[J]]=J;
    };
    for (auto& Layer : OrderLayers)
        std::stable_sort(Layer.begin(),Layer.end(),[&](int A,int B){return Order[A]<Order[B];});
    UpdateOrder();
    auto OrderCost=[&]()
    {
        double Cost=0;
        for (int I=0; I<static_cast<int>(OrderEdges.size()); ++I)
        {
            const OrderEdge& A=OrderEdges[I];
            Cost+=.001*A.Weight*std::abs(Order[A.From]+A.FromPort-Order[A.To]-A.ToPort);
            for (int J=I+1; J<static_cast<int>(OrderEdges.size()); ++J)
            {
                const OrderEdge& B=OrderEdges[J];
                if (VertexLayer[A.From]!=VertexLayer[B.From]) continue;
                const double Left=(Order[A.From]+A.FromPort)-(Order[B.From]+B.FromPort);
                const double Right=(Order[A.To]+A.ToPort)-(Order[B.To]+B.ToPort);
                if (Left*Right<0) Cost+=std::sqrt(A.Weight*B.Weight);
            }
        }
        return Cost;
    };
    double BestOrderCost=OrderCost();auto BestOrderLayers=OrderLayers;
    std::vector<std::vector<std::vector<int>>> SeedOrders={OrderLayers};
    for (int Pass=0; Pass<20; ++Pass)
    {
        for (int Step=0; Step<=LastLayer; ++Step)
        {
            const int L=(Pass%2)?LastLayer-Step:Step;
            std::vector<double> Barycenter=Order;
            for (int V : OrderLayers[L])
            {
                double Sum=0,Weight=0;
                const auto& Adjacent=(Pass%2)?OrderOut[V]:OrderIn[V];
                for (int EI : Adjacent)
                {
                    const auto& E=OrderEdges[EI];
                    const double Position=(Pass%2)?Order[E.To]+E.ToPort-E.FromPort:Order[E.From]+E.FromPort-E.ToPort;
                    Sum+=Position*E.Weight;Weight+=E.Weight;
                }
                if (Weight) Barycenter[V]=Sum/Weight;
            }
            auto& Layer=OrderLayers[L];
            std::stable_sort(Layer.begin(),Layer.end(),[&](int A,int B){return Barycenter[A]<Barycenter[B];});
            UpdateOrder();
        }
        const double Cost=OrderCost();
        if (Cost<BestOrderCost) {BestOrderCost=Cost;BestOrderLayers=OrderLayers;}
        if (Pass==0 || Pass==1 || Pass==3 || Pass==7 || Pass==13 || Pass==19) SeedOrders.push_back(OrderLayers);
    }
    for (auto& Layer : Layers) Layer.clear();
    for (int L=0; L<=LastLayer; ++L)
        for (int V : BestOrderLayers[L]) if (V<Count) Layers[L].push_back(V);
    for (auto& Layer : Layers)
    {
        double Y=0;
        for (int I : Layer) { Output.Positions[I]={ColumnX[Nodes[I].Layer],Y}; Y+=Nodes[I].Height+VerticalSpacing; }
    }
    double CanvasHeight=0;
    for (const auto& Layer : Layers)
    {
        double Height=0;
        for (int I : Layer) Height+=Nodes[I].Height+VerticalSpacing;
        CanvasHeight=std::max(CanvasHeight,Height-VerticalSpacing);
    }

    // Weighted isotonic packing: find the closest non-overlapping positions
    // to the desired pin alignments. Unlike a one-way clamp, it can move the
    // whole column up AND down and does not propagate vertical drift.
    auto Pack = [&](const std::vector<int>& Layer,const std::vector<double>& Desired)
    {
        struct Block { int First,Last; double Sum,Weight; };
        std::vector<Block> Blocks;
        std::vector<double> Base(Layer.size(),0);
        for (int J=0; J<static_cast<int>(Layer.size()); ++J)
        {
            if (J) Base[J]=Base[J-1]+Nodes[Layer[J-1]].Height+VerticalSpacing;
            Blocks.push_back({J,J,Desired[Layer[J]]-Base[J],1});
            while (Blocks.size()>1)
            {
                Block& B=Blocks.back(); Block& A=Blocks[Blocks.size()-2];
                if (A.Sum/A.Weight <= B.Sum/B.Weight) break;
                A.Last=B.Last; A.Sum+=B.Sum; A.Weight+=B.Weight; Blocks.pop_back();
            }
        }
        const double Slack=Layer.empty()?0:std::max(0.0,CanvasHeight-Base.back()-Nodes[Layer.back()].Height);
        for (const Block& B : Blocks)
            for (int J=B.First; J<=B.Last; ++J)
                Output.Positions[Layer[J]].Y=Base[J]+std::clamp(B.Sum/B.Weight,0.0,Slack);
    };
    auto Align = [&](int Passes)
    {
        std::vector<double> Desired(Count);
        for (int Pass=0; Pass<Passes; ++Pass)
            for (int Step=0; Step<=LastLayer; ++Step)
            {
                const int L=(Pass%2) ? LastLayer-Step : Step;
                for (int I : Layers[L])
                {
                    double Sum=0,Weight=0,Minimum=1e30,Maximum=-1e30;
                    auto Add = [&](double Y,double W){Sum+=Y*W;Weight+=W;Minimum=std::min(Minimum,Y);Maximum=std::max(Maximum,Y);};
                    for (int EI : In[I])
                    {
                        const Edge& E=Edges[EI];
                        Add(Output.Positions[E.From].Y+E.FromY-E.ToY,E.Weight);
                    }
                    for (int EI : Out[I])
                    {
                        const Edge& E=Edges[EI];
                        Add(Output.Positions[E.To].Y+E.ToY-E.FromY,E.Weight);
                    }
                    Desired[I]=Weight ? Sum/Weight : Output.Positions[I].Y;
                    // A shared source spans all of its consumers. Center the
                    // extremes as well as the average, reducing the worst wire.
                    if (In[I].empty() && Out[I].size()>2)
                        Desired[I]=(Minimum+Maximum)/2;
                }
                Pack(Layers[L],Desired);
            }
    };
    bool EnforceSpan=false;
    auto Score = [&](int* CrossingCount=nullptr)
    {
        std::vector<Point> Starts,Ends;
        double Cost=0;
        for (const Edge& E : Edges)
        {
            const Point A={Output.Positions[E.From].X+E.FromX,Output.Positions[E.From].Y+E.FromY};
            const Point B={Output.Positions[E.To].X+E.ToX,Output.Positions[E.To].Y+E.ToY};
            Starts.push_back(A); Ends.push_back(B);
            const double DY=(B.Y-A.Y)/Unit;
            Cost+=0.025*E.Weight*DY*DY;
            const double Span=std::max(std::abs(B.X-A.X)/HorizontalSpacing,std::abs(DY));
            if (EnforceSpan && Span>11.9) Cost+=500+500*(Span-11.9)*(Span-11.9);
            else if (!EnforceSpan && Span>12) Cost+=100*(Span-12)*(Span-12);
        }
        int Crossings=0,CenterCrossings=0;
        for (int I=0; I<static_cast<int>(Edges.size()); ++I)
            for (int J=I+1; J<static_cast<int>(Edges.size()); ++J)
            {
                const Edge& A=Edges[I]; const Edge& B=Edges[J];
                // Sharing a node is not sharing a pin. Interior crossings
                // between different input/output ports must still be scored;
                // Crosses already excludes an actual common endpoint.
                if (Crosses(Starts[I],Ends[I],Starts[J],Ends[J])) ++Crossings;
                auto Center=[&](int N){return Point{Output.Positions[N].X+Nodes[N].Width/2,Output.Positions[N].Y+Nodes[N].Height/2};};
                if (Crosses(Center(A.From),Center(A.To),Center(B.From),Center(B.To))) ++CenterCrossings;
            }
        if (CrossingCount) *CrossingCount=Crossings;
        // The center projection also penalizes a wire cutting across another
        // branch's body corridor, even when pin placement masks that crossing.
        const int Budget=std::max(8,static_cast<int>(Edges.size()));
        return Cost+Crossings*100+CenterCrossings*.02+
            (EnforceSpan?1000:100)*std::max(0,Crossings-Budget);
    };
    Align(16);
    // Equal-height ordering scores are only a seed: evaluate several sweep
    // results with the actual measured pin geometry and variable node heights.
    // A tall Select's output and selector are far apart, so the best virtual
    // crossing score need not be the best rendered graph.
    auto BestLayers=Layers;auto BestPositions=Output.Positions;
    double SeedScore=Score();
    for (const auto& Seed : SeedOrders)
    {
        for (auto& Layer : Layers) Layer.clear();
        for (int L=0; L<=LastLayer; ++L)
        {
            double Y=0;
            for (int V : Seed[L]) if (V<Count)
            {
                Layers[L].push_back(V);Output.Positions[V].Y=Y;
                Y+=Nodes[V].Height+VerticalSpacing;
            }
        }
        Align(16);
        const double Candidate=Score();
        if (Candidate<SeedScore) {SeedScore=Candidate;BestLayers=Layers;BestPositions=Output.Positions;}
    }
    Layers=BestLayers;Output.Positions=BestPositions;
    // Global edge scoring includes edges that skip columns. No asset reroutes
    // or virtual UEdGraph nodes are introduced to make those edges visible.
    double BestScore=Score();
    for (int Pass=0; Pass<4; ++Pass)
    {
        bool Changed=false;
        for (auto& Layer : Layers)
            for (int Distance=1; Distance<=3; ++Distance)
            for (int J=0; J+Distance<static_cast<int>(Layer.size()); ++J)
            {
                const auto Before=Output.Positions;
                std::swap(Layer[J],Layer[J+Distance]);
                Align(6);
                const double Candidate=Score();
                if (Candidate+1e-6 < BestScore)
                { BestScore=Candidate; Changed=true; }
                else { std::swap(Layer[J],Layer[J+Distance]); Output.Positions=Before; }
            }
        if (!Changed) break;
    }
    // Move two complete feeder branches together across all their columns.
    // Swapping one Select at a time can be trapped behind the other nodes of
    // its own animation branch, despite an overall branch swap being clearer.
    for (int Pass=0;Pass<3 && NextLeaf>1;++Pass)
    {
        bool Changed=false;
        for (int A=0;A<NextLeaf;++A) for (int B=A+1;B<NextLeaf;++B)
        {
            const auto BeforeLayers=Layers;const auto BeforePositions=Output.Positions;
            for (auto& Layer : Layers)
            {
                std::vector<int> Slots,First,Second;
                int Leading=-1;
                for (int J=0;J<static_cast<int>(Layer.size());++J)
                {
                    const int Owner=Branch[Layer[J]];
                    if (Owner!=A && Owner!=B) continue;
                    if (Leading<0) Leading=Owner;
                    Slots.push_back(J);
                    (Owner==A?First:Second).push_back(Layer[J]);
                }
                if (First.empty() || Second.empty()) continue;
                if (Leading==A) First.swap(Second);
                First.insert(First.end(),Second.begin(),Second.end());
                for (int J=0;J<static_cast<int>(Slots.size());++J) Layer[Slots[J]]=First[J];
            }
            Align(8);
            const double Candidate=Score();
            if (Candidate+1e-6<BestScore) {BestScore=Candidate;Changed=true;}
            else {Layers=BeforeLayers;Output.Positions=BeforePositions;}
        }
        if (!Changed) break;
    }
    int RemainingCrossings=0;Score(&RemainingCrossings);
    if (RemainingCrossings>std::max(8,static_cast<int>(Edges.size())))
    {
        // A bounded deterministic anneal escapes local transpose minima caused
        // by tall, asymmetric pin rows. Retain the best legal layout throughout.
        std::uint32_t RandomState=0x9e3779b9u+Count*31u+static_cast<unsigned>(Edges.size());
        auto Random=[&](){RandomState^=RandomState<<13;RandomState^=RandomState>>17;RandomState^=RandomState<<5;return RandomState;};
        std::vector<int> ActiveLayers;
        for (int L=0;L<=LastLayer;++L) if (Layers[L].size()>1) ActiveLayers.push_back(L);
        double CurrentScore=Score();
        auto OptimalLayers=Layers;auto OptimalPositions=Output.Positions;
        double OptimalScore=CurrentScore;
        const int EpochSteps=std::min(40000,std::max(6000,Count*400));
        const int Attempts=3*EpochSteps;
        for (int Step=0;Step<Attempts && !ActiveLayers.empty();++Step)
        {
            if (Step && Step%EpochSteps==0)
            {Layers=OptimalLayers;Output.Positions=OptimalPositions;CurrentScore=OptimalScore;}
            const auto BeforeLayers=Layers;const auto BeforePositions=Output.Positions;
            if (NextLeaf>1 && Random()%4==0)
            {
                const int A=Random()%NextLeaf,B=Random()%NextLeaf;
                if (A==B) continue;
                for (auto& Layer : Layers)
                {
                    std::vector<int> Slots,First,Second;int Leading=-1;
                    for (int J=0;J<static_cast<int>(Layer.size());++J)
                    {
                        const int Owner=Branch[Layer[J]];
                        if (Owner!=A && Owner!=B) continue;
                        if (Leading<0) Leading=Owner;
                        Slots.push_back(J);(Owner==A?First:Second).push_back(Layer[J]);
                    }
                    if (First.empty() || Second.empty()) continue;
                    if (Leading==A) First.swap(Second);
                    First.insert(First.end(),Second.begin(),Second.end());
                    for (int J=0;J<static_cast<int>(Slots.size());++J) Layer[Slots[J]]=First[J];
                }
            }
            else
            {
                auto& Layer=Layers[ActiveLayers[Random()%ActiveLayers.size()]];
                const int A=Random()%Layer.size(),B=Random()%Layer.size();
                if (A==B) continue;
                if (Random()%2) std::swap(Layer[A],Layer[B]);
                else if (A<B) std::rotate(Layer.begin()+A,Layer.begin()+A+1,Layer.begin()+B+1);
                else std::rotate(Layer.begin()+B,Layer.begin()+A,Layer.begin()+A+1);
            }
            Align(6);
            const double Candidate=Score();
            const double Fraction=1.0-static_cast<double>(Step%EpochSteps)/EpochSteps;
            const double Heat=Step/EpochSteps==0?400.0:Step/EpochSteps==1?2000.0:8000.0;
            const double Temperature=Heat*Fraction*Fraction+.1;
            const double Draw=(Random()+1.0)/4294967297.0;
            if (Candidate<CurrentScore || Draw<std::exp((CurrentScore-Candidate)/Temperature)) CurrentScore=Candidate;
            else {Layers=BeforeLayers;Output.Positions=BeforePositions;}
            if (CurrentScore<OptimalScore) {OptimalScore=CurrentScore;OptimalLayers=Layers;OptimalPositions=Output.Positions;}
        }
        Layers=OptimalLayers;Output.Positions=OptimalPositions;
    }
    // Remove empty horizontal pitch only after branch order has settled; this
    // retains that order while shortening shared-input buses. Measured boxes
    // still have at least 24px clearance in this compact pass.
    bool CompactColumns=false;
    for (const Edge& E : Edges)
        if (Output.Positions[E.To].X+E.ToX-Output.Positions[E.From].X-E.FromX>11.9*HorizontalSpacing)
            CompactColumns=true;
    if (CompactColumns)
    {
        X=0;
        for (int L=0;L<=LastLayer;++L) {ColumnX[L]=X;X+=ColumnWidth[L]+24;}
        for (int I=0;I<Count;++I) Output.Positions[I].X=ColumnX[Nodes[I].Layer];
    }
    EnforceSpan=true;
    double RefinedScore=Score();
    // Fine placement within the available row clearance fixes the residual
    // long wire without reordering a whole branch or changing a connection.
    for (int Pass=0;Pass<6;++Pass)
    {
        bool Changed=false;
        for (const auto& Layer : Layers)
            for (int J=0;J<static_cast<int>(Layer.size());++J)
            {
                const int I=Layer[J];const double OriginalY=Output.Positions[I].Y;
                const double Low=J?Output.Positions[Layer[J-1]].Y+Nodes[Layer[J-1]].Height+16:0;
                const double High=J+1<static_cast<int>(Layer.size())?Output.Positions[Layer[J+1]].Y-Nodes[I].Height-16:CanvasHeight-Nodes[I].Height;
                std::vector<double> Candidates={OriginalY-16,OriginalY+16};
                auto Add=[&](double Y){Candidates.push_back(Y);Candidates.push_back(Y-11.8*Unit);Candidates.push_back(Y+11.8*Unit);};
                for (int EI : In[I]) {const Edge& E=Edges[EI];Add(Output.Positions[E.From].Y+E.FromY-E.ToY);}
                for (int EI : Out[I]) {const Edge& E=Edges[EI];Add(Output.Positions[E.To].Y+E.ToY-E.FromY);}
                double BestY=OriginalY;
                for (double Y : Candidates)
                {
                    Output.Positions[I].Y=std::clamp(Y,Low,std::max(Low,High));
                    const double Candidate=Score();
                    if (Candidate+1e-6<RefinedScore) {RefinedScore=Candidate;BestY=Output.Positions[I].Y;Changed=true;}
                }
                Output.Positions[I].Y=BestY;
            }
        if (!Changed) break;
    }
    // Cached-pose producers and other disconnected islands have no real edge
    // to constrain their global Y. Pack their bounding boxes independently so
    // relaxation cannot leave a two-node chain thousands of pixels away.
    std::vector<int> Component(Count,-1);
    std::vector<std::vector<int>> Components;
    for (int Seed=0; Seed<Count; ++Seed)
    {
        if (Component[Seed]>=0) continue;
        const int C=static_cast<int>(Components.size());
        std::vector<int> Queue={Seed};Component[Seed]=C;
        for (int Head=0; Head<static_cast<int>(Queue.size()); ++Head)
        {
            const int I=Queue[Head];
            auto Visit=[&](int Other){if(Component[Other]<0){Component[Other]=C;Queue.push_back(Other);}};
            for (int EI : In[I]) Visit(Edges[EI].From);
            for (int EI : Out[I]) Visit(Edges[EI].To);
        }
        Components.push_back(Queue);
    }
    std::stable_sort(Components.begin(),Components.end(),[](const auto& A,const auto& B){return A.size()>B.size();});
    std::vector<int> Placed;
    for (const auto& Group : Components)
    {
        double Top=1e30;
        for (int I : Group) Top=std::min(Top,Output.Positions[I].Y);
        for (int I : Group) Output.Positions[I].Y-=Top;
        double Shift=0;
        for (int I : Group)
            for (int J : Placed)
                if (Output.Positions[I].X<Output.Positions[J].X+Nodes[J].Width && Output.Positions[J].X<Output.Positions[I].X+Nodes[I].Width)
                    Shift=std::max(Shift,Output.Positions[J].Y+Nodes[J].Height+VerticalSpacing-Output.Positions[I].Y);
        for (int I : Group) {Output.Positions[I].Y+=Shift;Placed.push_back(I);}
    }
    // Align complete one-to-one routes after column relaxation. Pin offsets,
    // not node tops, define the route. Pose/exec spines may have data feeders;
    // ordinary data routes qualify only when both ends are unbranched.
    std::vector<int> Previous(Count,-1),Next(Count,-1);
    for (int EI=0; EI<static_cast<int>(Edges.size()); ++EI)
    {
        const Edge& E=Edges[EI];
        const bool Eligible=E.Weight>=5 ? FlowOut[E.From]==1 && FlowIn[E.To]==1 :
            Out[E.From].size()==1 && In[E.To].size()==1;
        if (Eligible && Nodes[E.From].Layer<Nodes[E.To].Layer)
        { Next[E.From]=EI;Previous[E.To]=EI; }
    }
    for (int Head=0; Head<Count; ++Head)
    {
        if (Previous[Head]>=0 || Next[Head]<0) continue;
        std::vector<int> Route={Head};
        std::vector<double> Relative={0};
        while (Next[Route.back()]>=0)
        {
            const Edge& E=Edges[Next[Route.back()]];
            Relative.push_back(Relative.back()+E.FromY-E.ToY);
            Route.push_back(E.To);
        }
        std::vector<bool> Member(Count,false),Affected(Edges.size(),false);
        double Desired=0;
        for (int J=0; J<static_cast<int>(Route.size()); ++J)
        {
            Member[Route[J]]=true;
            Desired+=Output.Positions[Route[J]].Y-Relative[J];
        }
        Desired/=Route.size();
        for (int EI=0; EI<static_cast<int>(Edges.size()); ++EI)
            Affected[EI]=Member[Edges[EI].From] || Member[Edges[EI].To];
        auto LocalScore=[&](int& Crossings)
        {
            double Cost=0;Crossings=0;
            for (int EI=0; EI<static_cast<int>(Edges.size()); ++EI)
            {
                if (!Affected[EI]) continue;
                const Edge& E=Edges[EI];
                const Point A={Output.Positions[E.From].X+E.FromX,Output.Positions[E.From].Y+E.FromY};
                const Point B={Output.Positions[E.To].X+E.ToX,Output.Positions[E.To].Y+E.ToY};
                const double DY=(B.Y-A.Y)/Unit;
                Cost+=E.Weight*DY*DY;
                const double Span=std::max(std::abs(B.X-A.X)/HorizontalSpacing,std::abs(DY));
                if (Span>11.9) Cost+=100000*(1+(Span-11.9)*(Span-11.9));
                for (int OI=0; OI<static_cast<int>(Edges.size()); ++OI)
                {
                    if (OI==EI || (Affected[OI] && OI<EI)) continue;
                    const Edge& O=Edges[OI];
                    if (Crosses(A,B,{Output.Positions[O.From].X+O.FromX,Output.Positions[O.From].Y+O.FromY},
                        {Output.Positions[O.To].X+O.ToX,Output.Positions[O.To].Y+O.ToY})) ++Crossings;
                }
            }
            return Cost;
        };
        const auto Before=Output.Positions;
        int BeforeCrossings=0;const double BeforeCost=LocalScore(BeforeCrossings);
        std::vector<double> Candidates={Desired};
        for (int J=0; J<static_cast<int>(Route.size()); ++J)
        {
            const int I=Route[J];
            Candidates.push_back(Before[I].Y-Relative[J]);
            for (int O=0; O<Count; ++O)
                if (!Member[O] && Before[I].X<Before[O].X+Nodes[O].Width && Before[O].X<Before[I].X+Nodes[I].Width)
                {
                    Candidates.push_back(Before[O].Y+Nodes[O].Height+16-Relative[J]);
                    Candidates.push_back(Before[O].Y-Nodes[I].Height-16-Relative[J]);
                }
        }
        std::stable_sort(Candidates.begin(),Candidates.end(),[&](double A,double B){return std::abs(A-Desired)<std::abs(B-Desired);});
        bool Found=false;double Best=1e300;auto BestRoute=Before;
        int Evaluated=0;
        for (double Base : Candidates)
        {
            for (int J=0; J<static_cast<int>(Route.size()); ++J)
                Output.Positions[Route[J]].Y=std::round(Base+Relative[J]);
            bool Clear=true;
            for (int I : Route) for (int O=0; O<Count && Clear; ++O)
                if (!Member[O] && Output.Positions[I].X<Output.Positions[O].X+Nodes[O].Width && Output.Positions[O].X<Output.Positions[I].X+Nodes[I].Width &&
                    Output.Positions[I].Y<Output.Positions[O].Y+Nodes[O].Height+16 && Output.Positions[O].Y<Output.Positions[I].Y+Nodes[I].Height+16)
                    Clear=false;
            if (!Clear) continue;
            int Crossings=0;const double Cost=LocalScore(Crossings);
            if (Crossings<=BeforeCrossings && Cost<=std::max(BeforeCost,1.0)+1.0)
            {
                const double Candidate=Crossings*1000000.0+Cost+.000001*std::abs(Base-Desired);
                if (Candidate<Best) {Found=true;Best=Candidate;BestRoute=Output.Positions;}
            }
            if (++Evaluated>=32) break;
        }
        Output.Positions=Found?BestRoute:Before;
    }
    // Polish the integer coordinates that will actually be stored. Rounding
    // afterwards can open/close a clearance gap and invalidate the result.
    for (Point& P : Output.Positions) {P.X=std::round(P.X);P.Y=std::round(P.Y);}
    // Remove remaining locally avoidable defects. A move requires rectangle
    // clearance and cannot introduce an excessive edge. Crossings take
    // priority; alignment improves the complete route set, not just one link.
    auto Endpoint=[&](const Edge& E,bool Source)
    {
        const Point P=Output.Positions[Source?E.From:E.To];
        return Point{P.X+(Source?E.FromX:E.ToX),P.Y+(Source?E.FromY:E.ToY)};
    };
    auto Route=[&](int I,bool Upstream)
    {
        std::vector<int> Group={I};
        for (int Step=0;Step<Count;++Step)
        {
            const int EI=Upstream?Previous[I]:Next[I];if (EI<0) break;
            I=Upstream?Edges[EI].From:Edges[EI].To;Group.push_back(I);
        }
        return Group;
    };
    bool ProtectSpine=false;
    auto TryShift=[&](const std::vector<int>& A,double AY,const std::vector<int>& B,double BY,int MoveKind)
    {
        std::vector<bool> Moved(Count,false);
        for (int I : A) Moved[I]=true;
        for (int I : B) {if (Moved[I]) return false;Moved[I]=true;}
        const auto Before=Output.Positions;
        auto Measure=[&](int& Crossings,int& Kinks,double& Residual)
        {
            Crossings=Kinks=0;Residual=0;
            for (int EI=0;EI<static_cast<int>(Edges.size());++EI)
            {
                const Edge& E=Edges[EI];const Point P=Endpoint(E,true),Q=Endpoint(E,false);
                if (Next[E.From]==EI)
                {const double DY=std::abs(P.Y-Q.Y);Kinks+=DY>1;Residual+=DY*DY;}
                if (!Moved[E.From] && !Moved[E.To]) continue;
                for (int OI=0;OI<static_cast<int>(Edges.size());++OI)
                {
                    const Edge& O=Edges[OI];
                    if (EI==OI || ((Moved[O.From] || Moved[O.To]) && OI<EI)) continue;
                    Crossings+=Crosses(P,Q,Endpoint(O,true),Endpoint(O,false));
                }
            }
        };
        auto SpanPenalty=[&]()
        {
            double Penalty=0;
            for (const Edge& E : Edges)
            {const double Excess=std::max(0.0,std::abs(Endpoint(E,true).Y-Endpoint(E,false).Y)/Unit-11.9);Penalty+=Excess*Excess;}
            return Penalty;
        };
        const double OldSpanPenalty=SpanPenalty();
        int OldCrossings=0,OldKinks=0;double OldResidual=0;
        Measure(OldCrossings,OldKinks,OldResidual);
        for (int I : A) Output.Positions[I].Y+=std::round(AY);
        for (int I : B) Output.Positions[I].Y+=std::round(BY);
        bool Clear=true;
        for (int I=0;I<Count && Clear;++I) if (Moved[I])
            for (int J=0;J<Count;++J) if (I!=J && Output.Positions[I].X<Output.Positions[J].X+Nodes[J].Width && Output.Positions[J].X<Output.Positions[I].X+Nodes[I].Width &&
                Output.Positions[I].Y<Output.Positions[J].Y+Nodes[J].Height+16 && Output.Positions[J].Y<Output.Positions[I].Y+Nodes[I].Height+16)
            {Clear=false;break;}
        for (const Edge& E : Edges) if (Clear && (Moved[E.From] || Moved[E.To]))
        {
            if (ProtectSpine && E.Weight>=5 && FlowOut[E.From]==1 && FlowIn[E.To]==1 && Nodes[E.From].Layer<Nodes[E.To].Layer &&
                std::abs(Endpoint(E,true).Y-Endpoint(E,false).Y)>1) {Clear=false;break;}
            const double OldDY=std::abs(Before[E.From].Y+E.FromY-Before[E.To].Y-E.ToY)/Unit;
            const double NewDY=std::abs(Endpoint(E,true).Y-Endpoint(E,false).Y)/Unit;
            if (NewDY>std::max(12.0,OldDY)+1e-6) Clear=false;
        }
        if (Clear)
        {
            int Crossings=0,Kinks=0;double Residual=0;Measure(Crossings,Kinks,Residual);
            if (MoveKind==2 ? SpanPenalty()+1e-6<OldSpanPenalty :
                MoveKind==1 ? Crossings<OldCrossings : Crossings<=OldCrossings &&
                (Kinks<OldKinks || (Kinks==OldKinks && Residual+1e-6<OldResidual))) return true;
        }
        Output.Positions=Before;return false;
    };
    auto Polish=[&]()
    {
    for (int Pass=0;Pass<32;++Pass)
    {
        bool Changed=false;
        // Insert a route into a free row corridor as well as exchanging two
        // routes. Unequal node heights often make a direct swap impossible.
        if (Pass<4) for (int I=0;I<Count;++I)
        {
            const std::vector<int> Group=Previous[I]<0?Route(I,false):std::vector<int>{I};
            std::vector<bool> Member(Count,false);for (int N : Group) Member[N]=true;
            std::vector<double> Deltas;
            for (int N : Group)
            {
                for (int EI : In[N]) Deltas.push_back(Endpoint(Edges[EI],true).Y-Endpoint(Edges[EI],false).Y);
                for (int EI : Out[N]) Deltas.push_back(Endpoint(Edges[EI],false).Y-Endpoint(Edges[EI],true).Y);
                for (int J=0;J<Count;++J) if (!Member[J] && Output.Positions[N].X<Output.Positions[J].X+Nodes[J].Width && Output.Positions[J].X<Output.Positions[N].X+Nodes[N].Width)
                {
                    Deltas.push_back(Output.Positions[J].Y+Nodes[J].Height+16-Output.Positions[N].Y);
                    Deltas.push_back(Output.Positions[J].Y-Nodes[N].Height-16-Output.Positions[N].Y);
                }
            }
            // Deltas refer to the original position, even after accepting an
            // earlier candidate in this bounded insertion pass.
            const double OriginalY=Output.Positions[I].Y;
            for (double Delta : Deltas)
                if (TryShift(Group,OriginalY+Delta-Output.Positions[I].Y,{},0,1)) Changed=true;
        }
        for (int I=0;I<Count;++I) if (In[I].empty() && Out[I].size()>2)
        {
            double Minimum=1e30,Maximum=-1e30;
            for (int EI : Out[I])
            {const Edge& E=Edges[EI];const double Y=Endpoint(E,false).Y-E.FromY;Minimum=std::min(Minimum,Y);Maximum=std::max(Maximum,Y);}
            std::vector<double> Candidates={(Minimum+Maximum)/2,Minimum+11.8*Unit,Maximum-11.8*Unit};
            for (int J=0;J<Count;++J) if (I!=J && Output.Positions[I].X<Output.Positions[J].X+Nodes[J].Width && Output.Positions[J].X<Output.Positions[I].X+Nodes[I].Width)
            {
                Candidates.push_back(Output.Positions[J].Y+Nodes[J].Height+16);
                Candidates.push_back(Output.Positions[J].Y-Nodes[I].Height-16);
            }
            for (double Y : Candidates)
                if (TryShift({I},Y-Output.Positions[I].Y,{},0,2) || TryShift({I},Y-Output.Positions[I].Y,{},0,1)) Changed=true;
        }
        for (int EI=0;EI<static_cast<int>(Edges.size());++EI)
            for (int OI=EI+1;OI<static_cast<int>(Edges.size());++OI)
            {
                const Edge& E=Edges[EI];const Edge& O=Edges[OI];
                if (!Crosses(Endpoint(E,true),Endpoint(E,false),Endpoint(O,true),Endpoint(O,false))) continue;
                const double SourceDelta=Endpoint(O,true).Y-Endpoint(E,true).Y;
                const double TargetDelta=Endpoint(O,false).Y-Endpoint(E,false).Y;
                if (TryShift(Route(E.From,true),SourceDelta,Route(O.From,true),-SourceDelta,true) ||
                    TryShift(Route(E.To,false),TargetDelta,Route(O.To,false),-TargetDelta,true)) Changed=true;
            }
        for (int EI=0;EI<static_cast<int>(Edges.size());++EI)
        {
            const Edge& E=Edges[EI];if (Next[E.From]!=EI) continue;
            const double Delta=Endpoint(E,false).Y-Endpoint(E,true).Y;
            if (std::abs(Delta)>1 && (TryShift(Route(E.From,true),Delta,{},0,false) ||
                TryShift(Route(E.To,false),-Delta,{},0,false))) Changed=true;
        }
        if (!Changed) break;
    }
    };
    Polish();
    // Continuous pose/exec routes are the reading spine, not a soft crossing
    // score. Project each route onto its exact pin-height constraints, then
    // move auxiliary nodes around the route. All later moves are whole-group
    // translations, so reducing data-wire crossings cannot bend it again.
    std::vector<int> SpinePrevious(Count,-1),SpineNext(Count,-1);
    bool NeedsSpineProjection=false;
    for (int EI=0;EI<static_cast<int>(Edges.size());++EI)
    {
        const Edge& E=Edges[EI];
        if (E.Weight>=5 && FlowOut[E.From]==1 && FlowIn[E.To]==1 && Nodes[E.From].Layer<Nodes[E.To].Layer)
        {
            SpineNext[E.From]=EI;SpinePrevious[E.To]=EI;
            if (std::abs(Endpoint(E,true).Y-Endpoint(E,false).Y)>1) NeedsSpineProjection=true;
        }
    }
    if (NeedsSpineProjection)
    {
        struct RigidGroup {std::vector<int> Members;std::vector<double> Relative;double Base=0;};
        std::vector<RigidGroup> Groups;std::vector<bool> Owned(Count,false);
        const auto Prior=Output.Positions;
        for (int Head=0;Head<Count;++Head) if (SpinePrevious[Head]<0 && SpineNext[Head]>=0)
        {
            RigidGroup G;int I=Head;double Relative=0;
            for (int Step=0;Step<Count;++Step)
            {
                G.Members.push_back(I);G.Relative.push_back(Relative);Owned[I]=true;
                const int EI=SpineNext[I];if (EI<0) break;
                const Edge& E=Edges[EI];Relative+=E.FromY-E.ToY;I=E.To;
            }
            std::vector<double> Bases;
            for (int J=0;J<static_cast<int>(G.Members.size());++J) Bases.push_back(Prior[G.Members[J]].Y-G.Relative[J]);
            std::sort(Bases.begin(),Bases.end());G.Base=Bases[Bases.size()/2];Groups.push_back(G);
        }
        std::stable_sort(Groups.begin(),Groups.end(),[](const auto& A,const auto& B){return A.Members.size()>B.Members.size();});
        std::vector<int> Aux;
        for (int I=0;I<Count;++I) if (!Owned[I]) Aux.push_back(I);
        std::stable_sort(Aux.begin(),Aux.end(),[&](int A,int B){return Prior[A].Y<Prior[B].Y;});
        for (int I : Aux) Groups.push_back({{I},{0},Prior[I].Y});
        auto SetBase=[&](RigidGroup& G,double Base)
        {
            G.Base=Base;
            for (int J=0;J<static_cast<int>(G.Members.size());++J)
                Output.Positions[G.Members[J]].Y=std::round(Base+G.Relative[J]);
        };
        auto SameColumn=[&](int A,int B)
        {return Output.Positions[A].X<Output.Positions[B].X+Nodes[B].Width && Output.Positions[B].X<Output.Positions[A].X+Nodes[A].Width;};
        std::vector<bool> Reserved(Count,false);
        auto Clear=[&](const RigidGroup& G,const std::vector<bool>& Obstacle)
        {
            for (int I : G.Members) for (int O=0;O<Count;++O)
                if (Obstacle[O] && SameColumn(I,O) && Output.Positions[I].Y<Output.Positions[O].Y+Nodes[O].Height+16 &&
                    Output.Positions[O].Y<Output.Positions[I].Y+Nodes[I].Height+16) return false;
            return true;
        };
        auto Candidates=[&](const RigidGroup& G,const std::vector<bool>& Obstacle)
        {
            std::vector<double> Values={G.Base};
            for (int J=0;J<static_cast<int>(G.Members.size());++J)
            {
                const int I=G.Members[J];
                for (int O=0;O<Count;++O) if (Obstacle[O] && SameColumn(I,O))
                {
                    Values.push_back(Output.Positions[O].Y+Nodes[O].Height+17-G.Relative[J]);
                    Values.push_back(Output.Positions[O].Y-Nodes[I].Height-17-G.Relative[J]);
                }
            }
            return Values;
        };
        // Reserve the complete spine first, including its tall node bodies.
        // Auxiliary placement is allowed above or below it, never through it.
        for (RigidGroup& G : Groups)
        {
            const double Desired=G.Base;auto Values=Candidates(G,Reserved);
            std::stable_sort(Values.begin(),Values.end(),[&](double A,double B){return std::abs(A-Desired)<std::abs(B-Desired);});
            for (double Base : Values) {SetBase(G,Base);if (Clear(G,Reserved)) break;}
            for (int I : G.Members) Reserved[I]=true;
        }
        // The spine remains rigid while auxiliary rows are improved. A small
        // increase in crossings may be necessary for a readable straight path.
        auto SpineCost=[&]()
        {
            double Cost=0;
            for (const Edge& E : Edges)
            {
                const double DY=(Endpoint(E,true).Y-Endpoint(E,false).Y)/Unit;
                Cost+=E.Weight*DY*DY;
                const double Excess=std::max(0.,std::abs(DY)-11.9);
                Cost+=100000*Excess*Excess;
            }
            int Crossings=0;Score(&Crossings);
            return Cost+Crossings*100;
        };
        double BestCost=SpineCost();
        for (int Pass=0;Pass<5;++Pass)
        {
            bool Changed=false;
            for (int GI=0;GI<static_cast<int>(Groups.size());++GI)
            {
                RigidGroup& G=Groups[GI];const double Old=G.Base;
                std::vector<bool> Obstacle(Count,true);for (int I : G.Members) Obstacle[I]=false;
                auto Values=Candidates(G,Obstacle);
                for (int J=0;J<static_cast<int>(G.Members.size());++J)
                {
                    const int I=G.Members[J];
                    for (int EI : In[I]) {const Edge& E=Edges[EI];if (Obstacle[E.From]) Values.push_back(Endpoint(E,true).Y-E.ToY-G.Relative[J]);}
                    for (int EI : Out[I]) {const Edge& E=Edges[EI];if (Obstacle[E.To]) Values.push_back(Endpoint(E,false).Y-E.FromY-G.Relative[J]);}
                }
                double BestBase=Old;
                for (double Base : Values)
                {
                    SetBase(G,Base);if (!Clear(G,Obstacle)) continue;
                    const double Cost=SpineCost();
                    if (Cost+1e-6<BestCost) {BestCost=Cost;BestBase=Base;Changed=true;}
                }
                SetBase(G,BestBase);
            }
            if (!Changed) break;
        }
    }
    // Resolve any auxiliary defects exposed by reserving the spine. Reuse
    // the existing route polish, now forbidden from bending pose/exec links.
    ProtectSpine=true;
    Polish();
    double MinY=Output.Positions[0].Y;
    for (const Point& P : Output.Positions) MinY=std::min(MinY,P.Y);
    for (Point& P : Output.Positions) { P.X=std::round(P.X); P.Y=std::round(P.Y-MinY); }
    Score(&Output.Crossings);
    for (const Edge& E : Edges)
        if (Nodes[E.To].Layer-Nodes[E.From].Layer>1) ++Output.LongEdges;
    for (const Node& N : Nodes) Output.Layers.push_back(N.Layer);
    return Output;
}

struct WrappedConfig
{
    double MaxWidth = 0.0;
    double Horizontal = 350.0;
    double Vertical = 80.0;
    double RegionSpacing = 120.0;
    double RowSpacing = 120.0;
    double RegionPadX = 44.0;
    double RegionPadTop = 76.0;
    double RegionPadBottom = 44.0;
    bool bReserveCommentFrames = false;
    bool bSplitOversizedRegions = true;
};

struct RegionBox
{
    int RegionIndex = 0;
    double X = 0.0;
    double Y = 0.0;
    double Width = 0.0;
    double Height = 0.0;
    int Row = 0;
    std::vector<int> NodeIndices;
};

struct WrappedResult
{
    std::vector<Point> Positions;
    std::vector<int> Layers;
    std::vector<RegionBox> Regions;
    int RowCount = 1;
    bool bWrapped = false;
};

inline Result ArrangeSubset(const std::vector<Node>& AllNodes, const std::vector<Edge>& AllEdges,
    const std::vector<int>& Subset, double Horizontal, double Vertical)
{
    const int K = static_cast<int>(Subset.size());
    std::vector<int> LocalIndex(AllNodes.size(), -1);
    std::vector<Node> SubNodes;
    SubNodes.reserve(K);
    for (int I = 0; I < K; ++I)
    {
        LocalIndex[Subset[I]] = I;
        SubNodes.push_back(AllNodes[Subset[I]]);
    }
    std::vector<Edge> SubEdges;
    for (const Edge& E : AllEdges)
    {
        if (E.From >= 0 && E.To >= 0 &&
            E.From < static_cast<int>(LocalIndex.size()) && E.To < static_cast<int>(LocalIndex.size()) &&
            LocalIndex[E.From] >= 0 && LocalIndex[E.To] >= 0)
        {
            Edge SE = E;
            SE.From = LocalIndex[E.From];
            SE.To = LocalIndex[E.To];
            SubEdges.push_back(SE);
        }
    }
    // Re-normalize local layers starting from 0 via topological order so each region compacts cleanly.
    std::vector<std::vector<int>> SubIn(K);
    for (const Edge& SE : SubEdges) SubIn[SE.To].push_back(SE.From);
    std::vector<int> LocalLayer(K, -1);
    int Assigned = 0;
    while (Assigned < K)
    {
        std::vector<int> Ready;
        for (int I = 0; I < K; ++I)
        {
            if (LocalLayer[I] >= 0) continue;
            bool AllReady = true;
            for (int P : SubIn[I]) if (LocalLayer[P] < 0) { AllReady = false; break; }
            if (AllReady) Ready.push_back(I);
        }
        if (Ready.empty())
        {
            int Best = -1;
            for (int I = 0; I < K; ++I)
                if (LocalLayer[I] < 0 && (Best < 0 || SubNodes[I].Layer < SubNodes[Best].Layer)) Best = I;
            Ready.push_back(Best);
        }
        for (int I : Ready)
        {
            int L = 0;
            for (int P : SubIn[I]) if (LocalLayer[P] >= 0) L = std::max(L, LocalLayer[P] + 1);
            LocalLayer[I] = L;
            ++Assigned;
        }
    }
    for (int I = 0; I < K; ++I) SubNodes[I].Layer = LocalLayer[I];
    return Arrange(SubNodes, SubEdges, Horizontal, Vertical);
}

inline std::vector<std::vector<int>> SplitRegionIntoWidthChunks(
    const std::vector<Node>& AllNodes, const std::vector<Edge>& AllEdges,
    const std::vector<int>& Subset, const WrappedConfig& Config)
{
    const int K = static_cast<int>(Subset.size());
    if (K <= 1 || Config.MaxWidth <= 0.0) return {Subset};

    std::vector<int> LocalIndex(AllNodes.size(), -1);
    for (int I = 0; I < K; ++I) LocalIndex[Subset[I]] = I;

    std::vector<std::vector<int>> InAll(K), OutAll(K), ExecOut(K), ExecIn(K);
    for (const Edge& E : AllEdges)
    {
        if (E.From < 0 || E.To < 0 ||
            E.From >= static_cast<int>(LocalIndex.size()) || E.To >= static_cast<int>(LocalIndex.size()))
            continue;
        const int U = LocalIndex[E.From], V = LocalIndex[E.To];
        if (U < 0 || V < 0 || U == V) continue;
        OutAll[U].push_back(V);
        InAll[V].push_back(U);
        if (E.Weight >= 5.0)
        {
            ExecOut[U].push_back(V);
            ExecIn[V].push_back(U);
        }
    }

    // Identify spine nodes (execution-chain nodes if present, else all nodes ordered by layer).
    std::vector<bool> IsSpine(K, false);
    int SpineCount = 0;
    for (int I = 0; I < K; ++I)
    {
        if (!ExecIn[I].empty() || !ExecOut[I].empty()) { IsSpine[I] = true; ++SpineCount; }
    }

    // Build topological ordering of spine steps (or layer-ordered nodes for pure data graphs).
    std::vector<int> OrderedSpine;
    if (SpineCount >= 2)
    {
        std::vector<int> InDeg(K, 0);
        for (int I = 0; I < K; ++I) if (IsSpine[I]) InDeg[I] = static_cast<int>(ExecIn[I].size());
        std::vector<bool> Visited(K, false);
        while (static_cast<int>(OrderedSpine.size()) < SpineCount)
        {
            int Pick = -1;
            for (int I = 0; I < K; ++I)
            {
                if (!IsSpine[I] || Visited[I] || InDeg[I] > 0) continue;
                if (Pick < 0 || AllNodes[Subset[I]].Layer < AllNodes[Subset[Pick]].Layer) Pick = I;
            }
            if (Pick < 0)
            {
                for (int I = 0; I < K; ++I)
                    if (IsSpine[I] && !Visited[I] && (Pick < 0 || AllNodes[Subset[I]].Layer < AllNodes[Subset[Pick]].Layer)) Pick = I;
            }
            Visited[Pick] = true;
            OrderedSpine.push_back(Pick);
            for (int V : ExecOut[Pick]) if (IsSpine[V] && !Visited[V]) --InDeg[V];
        }
    }
    else
    {
        OrderedSpine.resize(K);
        std::iota(OrderedSpine.begin(), OrderedSpine.end(), 0);
        std::stable_sort(OrderedSpine.begin(), OrderedSpine.end(), [&](int A, int B)
        {
            return AllNodes[Subset[A]].Layer < AllNodes[Subset[B]].Layer;
        });
    }

    // Group each spine step with its unplaced pure upstream feeders so feeders stay beside their consumer.
    std::vector<bool> Claimed(K, false);
    std::vector<std::vector<int>> AtomicSteps;
    for (int S : OrderedSpine)
    {
        if (Claimed[S]) continue;
        std::vector<int> Step;
        std::vector<int> Stack = {S};
        Claimed[S] = true;
        while (!Stack.empty())
        {
            const int Cur = Stack.back();
            Stack.pop_back();
            Step.push_back(Cur);
            for (int P : InAll[Cur])
            {
                if (!Claimed[P] && !IsSpine[P])
                {
                    Claimed[P] = true;
                    Stack.push_back(P);
                }
            }
        }
        AtomicSteps.push_back(std::move(Step));
    }
    // Attach any remaining unclaimed pure nodes (e.g. disconnected or trailing sinks) to their feeder's step or a final step.
    std::vector<int> Leftovers;
    for (int I = 0; I < K; ++I) if (!Claimed[I]) Leftovers.push_back(I);
    if (!Leftovers.empty()) AtomicSteps.push_back(std::move(Leftovers));

    const double Pad = Config.bReserveCommentFrames ? Config.RegionPadX * 2.0 : 0.0;
    const double InnerBudget = std::max(300.0, Config.MaxWidth - Pad);

    auto EstimateChunkWidth = [&](const std::vector<int>& LocalMembers) -> double
    {
        if (LocalMembers.empty()) return 0.0;
        std::vector<int> GlobalMembers;
        GlobalMembers.reserve(LocalMembers.size());
        for (int M : LocalMembers) GlobalMembers.push_back(Subset[M]);
        // Fast layer-column width estimate first; exact Arrange check if borderline.
        std::unordered_map<int, double> ColWidth;
        int MinL = std::numeric_limits<int>::max(), MaxL = std::numeric_limits<int>::min();
        for (int G : GlobalMembers)
        {
            const int L = AllNodes[G].Layer;
            MinL = std::min(MinL, L);
            MaxL = std::max(MaxL, L);
            double& W = ColWidth[L];
            W = std::max(W, AllNodes[G].Width);
        }
        double Total = 0.0;
        int Cols = 0;
        for (const auto& KV : ColWidth) { Total += KV.second; ++Cols; }
        if (Cols > 1) Total += (Cols - 1) * std::max(80.0, Config.Horizontal);
        return Total;
    };

    std::vector<std::vector<int>> Chunks;
    std::vector<int> Current;
    for (const auto& Step : AtomicSteps)
    {
        std::vector<int> Trial = Current;
        Trial.insert(Trial.end(), Step.begin(), Step.end());
        if (!Current.empty() && EstimateChunkWidth(Trial) > InnerBudget)
        {
            std::vector<int> GlobalChunk;
            GlobalChunk.reserve(Current.size());
            for (int M : Current) GlobalChunk.push_back(Subset[M]);
            Chunks.push_back(std::move(GlobalChunk));
            Current.clear();
        }
        Current.insert(Current.end(), Step.begin(), Step.end());
    }
    if (!Current.empty())
    {
        std::vector<int> GlobalChunk;
        GlobalChunk.reserve(Current.size());
        for (int M : Current) GlobalChunk.push_back(Subset[M]);
        Chunks.push_back(std::move(GlobalChunk));
    }
    return Chunks;
}

inline WrappedResult ArrangeWrapped(const std::vector<Node>& Nodes, const std::vector<Edge>& Edges,
    const std::vector<std::vector<int>>& ExplicitRegions, const WrappedConfig& Config)
{
    WrappedResult Out;
    const int Count = static_cast<int>(Nodes.size());
    if (Count == 0) return Out;

    // Build initial region list.
    std::vector<std::vector<int>> RawRegions;
    if (!ExplicitRegions.empty())
    {
        RawRegions = ExplicitRegions;
    }
    else
    {
        std::vector<int> All(Count);
        std::iota(All.begin(), All.end(), 0);
        RawRegions.push_back(std::move(All));
    }

    // Optionally split any oversized region into width-bounded chunks.
    std::vector<std::vector<int>> FinalRegions;
    for (const auto& Region : RawRegions)
    {
        if (Region.empty()) continue;
        if (Config.bSplitOversizedRegions && Config.MaxWidth > 0.0 && Region.size() > 1)
        {
            // Check arranged width of this region first when small enough, else split directly.
            const Result Trial = ArrangeSubset(Nodes, Edges, Region, Config.Horizontal, Config.Vertical);
            double MinX = 1e30, MaxX = -1e30;
            for (int I = 0; I < static_cast<int>(Region.size()); ++I)
            {
                MinX = std::min(MinX, Trial.Positions[I].X);
                MaxX = std::max(MaxX, Trial.Positions[I].X + Nodes[Region[I]].Width);
            }
            const double Pad = Config.bReserveCommentFrames ? Config.RegionPadX * 2.0 : 0.0;
            if ((MaxX - MinX) + Pad > Config.MaxWidth)
            {
                auto Split = SplitRegionIntoWidthChunks(Nodes, Edges, Region, Config);
                for (auto& Chunk : Split) if (!Chunk.empty()) FinalRegions.push_back(std::move(Chunk));
                continue;
            }
        }
        FinalRegions.push_back(Region);
    }

    // If only 1 region survived and it fits, arrange directly without multi-row overhead.
    Out.Positions.assign(Count, Point{0.0, 0.0});
    Out.Layers.assign(Count, 0);

    const double PadX = Config.bReserveCommentFrames ? Config.RegionPadX : 0.0;
    const double PadTop = Config.bReserveCommentFrames ? Config.RegionPadTop : 0.0;
    const double PadBottom = Config.bReserveCommentFrames ? Config.RegionPadBottom : 0.0;

    struct ArrangedBox
    {
        Result Layout;
        double MinX = 0.0, MinY = 0.0;
        double InnerW = 0.0, InnerH = 0.0;
        double OuterW = 0.0, OuterH = 0.0;
    };
    std::vector<ArrangedBox> Boxes(FinalRegions.size());
    for (size_t R = 0; R < FinalRegions.size(); ++R)
    {
        const auto& Members = FinalRegions[R];
        ArrangedBox& B = Boxes[R];
        B.Layout = ArrangeSubset(Nodes, Edges, Members, Config.Horizontal, Config.Vertical);
        B.MinX = 1e30; B.MinY = 1e30;
        double MaxX = -1e30, MaxY = -1e30;
        for (size_t I = 0; I < Members.size(); ++I)
        {
            const Point& P = B.Layout.Positions[I];
            B.MinX = std::min(B.MinX, P.X);
            B.MinY = std::min(B.MinY, P.Y);
            MaxX = std::max(MaxX, P.X + Nodes[Members[I]].Width);
            MaxY = std::max(MaxY, P.Y + Nodes[Members[I]].Height);
        }
        B.InnerW = std::max(0.0, MaxX - B.MinX);
        B.InnerH = std::max(0.0, MaxY - B.MinY);
        B.OuterW = B.InnerW + PadX * 2.0;
        B.OuterH = B.InnerH + PadTop + PadBottom;
    }

    // Shelf-pack regions left-to-right, wrapping onto a new row whenever MaxWidth is exceeded.
    const double Budget = (Config.MaxWidth > 0.0) ? Config.MaxWidth : 1e30;
    double CurX = 0.0;
    double CurY = 0.0;
    double RowH = 0.0;
    int RowIdx = 0;
    for (size_t R = 0; R < FinalRegions.size(); ++R)
    {
        const ArrangedBox& B = Boxes[R];
        if (CurX > 0.0 && CurX + B.OuterW > Budget)
        {
            CurX = 0.0;
            CurY += RowH + Config.RowSpacing;
            RowH = 0.0;
            ++RowIdx;
        }
        RegionBox RB;
        RB.RegionIndex = static_cast<int>(R);
        RB.X = std::round(CurX);
        RB.Y = std::round(CurY);
        RB.Width = std::ceil(B.OuterW);
        RB.Height = std::ceil(B.OuterH);
        RB.Row = RowIdx;
        RB.NodeIndices = FinalRegions[R];

        for (size_t I = 0; I < FinalRegions[R].size(); ++I)
        {
            const int GlobalIdx = FinalRegions[R][I];
            Out.Positions[GlobalIdx] = {
                std::round(RB.X + PadX + (B.Layout.Positions[I].X - B.MinX)),
                std::round(RB.Y + PadTop + (B.Layout.Positions[I].Y - B.MinY))
            };
            Out.Layers[GlobalIdx] = B.Layout.Layers[I];
        }
        Out.Regions.push_back(std::move(RB));
        CurX += B.OuterW + Config.RegionSpacing;
        RowH = std::max(RowH, B.OuterH);
    }

    Out.RowCount = RowIdx + 1;
    Out.bWrapped = (Out.Regions.size() > 1 || Out.RowCount > 1);
    return Out;
}
}
